#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "esp.h"

#ifndef IMGUI_DEFINE_MATH_OPERATORS
#define IMGUI_DEFINE_MATH_OPERATORS
#endif

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <mutex>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <sys/uio.h>
#include <unistd.h>
#endif

namespace x3d::esp {

namespace {

constexpr float kPi = 3.14159265358979323846f;

// Player bone indices (read from m_modelState bone array, stride 0x20).
constexpr int kBonePelvis = 1;
constexpr int kBoneSpine0 = 2;
constexpr int kBoneSpine1 = 3;
constexpr int kBoneSpine2 = 4;
constexpr int kBoneChest = 5;
constexpr int kBoneNeck = 6;
constexpr int kBoneShoulderL = 8;
constexpr int kBoneElbowL = 9;
constexpr int kBoneHandL = 10;
constexpr int kBoneShoulderR = 12;
constexpr int kBoneElbowR = 13;
constexpr int kBoneHandR = 14;
constexpr int kBoneHipL = 17;
constexpr int kBoneKneeL = 18;
constexpr int kBoneFootL = 19;
constexpr int kBoneHipR = 20;
constexpr int kBoneKneeR = 21;
constexpr int kBoneFootR = 22;
constexpr int kMaxBones = 32;

struct BoneLink {
    int a;
    int b;
};

constexpr BoneLink kSkeletonLinks[] = {
    {kBonePelvis, kBoneSpine0}, {kBoneSpine0, kBoneSpine1}, {kBoneSpine1, kBoneSpine2},
    {kBoneSpine2, kBoneChest},  {kBoneChest, kBoneNeck},
    {kBoneChest, kBoneShoulderL}, {kBoneShoulderL, kBoneElbowL}, {kBoneElbowL, kBoneHandL},
    {kBoneChest, kBoneShoulderR}, {kBoneShoulderR, kBoneElbowR}, {kBoneElbowR, kBoneHandR},
    {kBonePelvis, kBoneHipL},   {kBoneHipL, kBoneKneeL},   {kBoneKneeL, kBoneFootL},
    {kBonePelvis, kBoneHipR},   {kBoneHipR, kBoneKneeR},   {kBoneKneeR, kBoneFootR},
};

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

inline Vec3 operator+(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(const Vec3& a, float s) { return {a.x * s, a.y * s, a.z * s}; }

inline float vec_length(const Vec3& v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }

inline bool finite_vec(const Vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

inline bool valid_vec(const Vec3& v) {
    return finite_vec(v) && std::fabs(v.x) < 100000.0f && std::fabs(v.y) < 100000.0f &&
           std::fabs(v.z) < 100000.0f;
}

inline bool valid_ptr(std::uintptr_t ptr) {
    return ptr >= 0x10000u && ptr < 0x00007FFFFFFFFFFFull;
}

inline float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

inline Color mix_color(const Color& a, const Color& b, float t) {
    t = clamp01(t);
    return Color{a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t,
                 a.a + (b.a - a.a) * t};
}

inline Color scale_rgb(const Color& c, float mul) {
    return Color{clamp01(c.r * mul), clamp01(c.g * mul), clamp01(c.b * mul), c.a};
}

inline Color apply_alpha(const Color& c, float mul) {
    Color out = c;
    out.a = clamp01(c.a * clamp01(mul));
    return out;
}

inline ImU32 col_u32(const Color& c, float extra_alpha = 1.0f) {
    const int r = static_cast<int>(std::lround(clamp01(c.r) * 255.0f));
    const int g = static_cast<int>(std::lround(clamp01(c.g) * 255.0f));
    const int b = static_cast<int>(std::lround(clamp01(c.b) * 255.0f));
    const int a = static_cast<int>(std::lround(clamp01(c.a * extra_alpha) * 255.0f));
    return IM_COL32(r, g, b, a);
}

inline double now_seconds() {
    using clock = std::chrono::steady_clock;
    return std::chrono::duration<double>(clock::now().time_since_epoch()).count();
}

// ---------------------------------------------------------------------------
// Read-only platform memory access
// ---------------------------------------------------------------------------
bool default_read_memory(std::uintptr_t address, void* buffer, std::size_t size) {
    if (address == 0 || buffer == nullptr || size == 0) return false;
#if defined(_WIN32)
    SIZE_T bytes_read = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(address), buffer,
                             size, &bytes_read) != FALSE && bytes_read == size;
#else
    iovec local{buffer, size};
    iovec remote{reinterpret_cast<void*>(address), size};
    const ssize_t n = ::process_vm_readv(::getpid(), &local, 1, &remote, 1, 0);
    return n == static_cast<ssize_t>(size);
#endif
}

// ---------------------------------------------------------------------------
// World-to-screen
// ---------------------------------------------------------------------------
struct Projection {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    bool valid = false;
};

Projection project_raw(const float matrix[16], const Vec3& pos) {
    Projection out{};
    if (matrix == nullptr) return out;
    const float cx = matrix[0] * pos.x + matrix[1] * pos.y + matrix[2] * pos.z + matrix[3];
    const float cy = matrix[4] * pos.x + matrix[5] * pos.y + matrix[6] * pos.z + matrix[7];
    const float cw = matrix[12] * pos.x + matrix[13] * pos.y + matrix[14] * pos.z + matrix[15];
    out.w = cw;
    if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(cw)) return out;
    if (cw < 0.01f) return out;
    out.x = cx;
    out.y = cy;
    out.valid = true;
    return out;
}

bool world_to_screen(const float matrix[16], const Vec3& pos, float screen_w, float screen_h,
                     ImVec2& out) {
    if (screen_w <= 0.0f || screen_h <= 0.0f) return false;
    const Projection p = project_raw(matrix, pos);
    if (!p.valid) return false;
    const float sx = (screen_w * 0.5f) * (1.0f + p.x / p.w);
    const float sy = (screen_h * 0.5f) * (1.0f - p.y / p.w);
    if (!std::isfinite(sx) || !std::isfinite(sy)) return false;
    out = ImVec2{sx, sy};
    return true;
}

bool offscreen_direction(const float matrix[16], const Vec3& pos, ImVec2& dir) {
    const float cx = matrix[0] * pos.x + matrix[1] * pos.y + matrix[2] * pos.z + matrix[3];
    const float cy = matrix[4] * pos.x + matrix[5] * pos.y + matrix[6] * pos.z + matrix[7];
    const float cw = matrix[12] * pos.x + matrix[13] * pos.y + matrix[14] * pos.z + matrix[15];
    if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(cw)) return false;
    float nx = 0.0f;
    float ny = 0.0f;
    if (cw >= 0.01f) {
        nx = cx / cw;
        ny = cy / cw;
    } else {
        const float denom = std::max(0.01f, std::fabs(cw));
        nx = cx / denom;
        ny = cy / denom;
    }
    const float dx = nx;
    const float dy = -ny;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (!std::isfinite(len) || len < 1e-5f) {
        dir = ImVec2{0.0f, -1.0f};
        return true;
    }
    dir = ImVec2{dx / len, dy / len};
    return true;
}

// ---------------------------------------------------------------------------
// OBS / stream capture detection (stream-proof mode)
// ---------------------------------------------------------------------------
std::string to_lower_ascii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

[[maybe_unused]] bool contains_stream_name(const std::string& text) {
    const std::string lower = to_lower_ascii(text);
    static constexpr const char* kMarkers[] = {"obs", "streamlabs", "obs-studio", "obs64",
                                               "obs32"};
    for (const char* marker : kMarkers) {
        if (lower.find(marker) != std::string::npos) return true;
    }
    return false;
}

#if defined(_WIN32)
std::string wide_to_ascii(const wchar_t* text) {
    if (text == nullptr) return std::string();
    std::string out;
    for (const wchar_t* p = text; *p != L'\0'; ++p) {
        out.push_back(*p >= 32 && *p < 127 ? static_cast<char>(*p) : ' ');
    }
    return out;
}

struct StreamEnumState {
    DWORD self_pid = 0;
    bool found = false;
};

BOOL CALLBACK stream_window_cb(HWND hwnd, LPARAM lparam) {
    auto* state = reinterpret_cast<StreamEnumState*>(lparam);
    if (state == nullptr || state->found) return TRUE;
    if (!IsWindowVisible(hwnd)) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == state->self_pid) return TRUE;
    wchar_t title[256] = {};
    wchar_t cls[256] = {};
    GetWindowTextW(hwnd, title, 255);
    GetClassNameW(hwnd, cls, 255);
    if (contains_stream_name(wide_to_ascii(title)) ||
        contains_stream_name(wide_to_ascii(cls))) {
        state->found = true;
        return FALSE;
    }
    return TRUE;
}
#else
bool scan_proc_for_streaming() {
    DIR* dir = ::opendir("/proc");
    if (dir == nullptr) return false;
    bool found = false;
    while (dirent* ent = ::readdir(dir)) {
        if (ent->d_name[0] < '0' || ent->d_name[0] > '9') continue;
        std::string comm_path = std::string("/proc/") + ent->d_name + "/comm";
        std::ifstream file(comm_path);
        if (!file) continue;
        std::string comm;
        std::getline(file, comm);
        const std::string lower = to_lower_ascii(comm);
        if (lower.rfind("obs", 0) == 0 || lower.find("streamlabs") != std::string::npos) {
            found = true;
            break;
        }
    }
    ::closedir(dir);
    return found;
}
#endif

bool is_streaming_active() {
    static double last_check = 0.0;
    static bool cached = false;
    static std::mutex mtx;
    const double now = now_seconds();
    std::lock_guard<std::mutex> lock(mtx);
    if (now - last_check < 1.0) return cached;
    last_check = now;
#if defined(_WIN32)
    StreamEnumState state{GetCurrentProcessId(), false};
    EnumWindows(stream_window_cb, reinterpret_cast<LPARAM>(&state));
    cached = state.found;
#else
    cached = scan_proc_for_streaming();
#endif
    return cached;
}

// ---------------------------------------------------------------------------
// Weapon names / compact icons
// ---------------------------------------------------------------------------
struct WeaponInfo {
    const char* name;
    const char* icon;
};

WeaponInfo weapon_info_for(int def_index) {
    switch (def_index) {
        case 1: return {"Desert Eagle", "DE"};
        case 2: return {"Dual Berettas", "DUAL"};
        case 3: return {"Five-SeveN", "FIVE"};
        case 4: return {"Glock-18", "GLK"};
        case 7: return {"AK-47", "AK"};
        case 8: return {"AUG", "AUG"};
        case 9: return {"AWP", "AWP"};
        case 10: return {"FAMAS", "FAM"};
        case 11: return {"G3SG1", "G3"};
        case 13: return {"Galil AR", "GAL"};
        case 14: return {"M4A4", "M4"};
        case 16: return {"M4A1-S", "M4S"};
        case 17: return {"MAC-10", "MAC"};
        case 19: return {"P90", "P90"};
        case 20: return {"MAG-7", "MAG"};
        case 23: return {"MP5-SD", "MP5"};
        case 24: return {"UMP-45", "UMP"};
        case 25: return {"XM1014", "XM"};
        case 26: return {"PP-Bizon", "BIZ"};
        case 27: return {"MAG-7", "MAG"};
        case 28: return {"Negev", "NEG"};
        case 29: return {"Sawed-Off", "SAW"};
        case 30: return {"Tec-9", "TEC"};
        case 31: return {"Zeus x27", "ZEUS"};
        case 32: return {"P2000", "P2K"};
        case 33: return {"MP7", "MP7"};
        case 34: return {"MP9", "MP9"};
        case 35: return {"Nova", "NOVA"};
        case 36: return {"P250", "P250"};
        case 37: return {"Shield", "SHD"};
        case 38: return {"SCAR-20", "SCAR"};
        case 39: return {"SG 553", "SG"};
        case 40: return {"SSG 08", "SSG"};
        case 42: return {"Knife", "KNF"};
        case 43: return {"Flashbang", "FLASH"};
        case 44: return {"HE Grenade", "HE"};
        case 45: return {"Smoke Grenade", "SMK"};
        case 46: return {"Molotov", "MOL"};
        case 47: return {"Decoy Grenade", "DEC"};
        case 48: return {"Incendiary", "INC"};
        case 49: return {"C4 Explosive", "C4"};
        case 50: return {"Kevlar", "KEV"};
        case 51: return {"Kevlar + Helmet", "HELM"};
        case 59: return {"Knife", "KNF"};
        case 60: return {"M4A1-S", "M4S"};
        case 61: return {"USP-S", "USP"};
        case 63: return {"CZ75-Auto", "CZ"};
        case 64: return {"R8 Revolver", "R8"};
        default: return {"Weapon", "WPN"};
    }
}

std::string format_weapon(int def_index, const Config& cfg) {
    if (def_index <= 0) return std::string();
    const WeaponInfo info = weapon_info_for(def_index);
    if (cfg.weapon_mode == WeaponMode::Icon) return std::string(info.icon);
    char buf[96];
    std::snprintf(buf, sizeof(buf), "%s", info.name);
    return std::string(buf);
}

std::string sanitize_text(const char* raw, std::size_t max_len) {
    if (raw == nullptr) return std::string();
    std::string out;
    out.reserve(std::min<std::size_t>(max_len, 48));
    for (std::size_t i = 0; i < max_len && raw[i] != '\0'; ++i) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c >= 32 && c < 127) {
            out.push_back(static_cast<char>(c));
        } else if (c == '\t') {
            out.push_back(' ');
        }
        if (out.size() >= 48) break;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

// ---------------------------------------------------------------------------
// JSON helpers
// ---------------------------------------------------------------------------
std::string color_to_hex(const Color& c) {
    char buf[16];
    const int r = static_cast<int>(std::lround(clamp01(c.r) * 255.0f));
    const int g = static_cast<int>(std::lround(clamp01(c.g) * 255.0f));
    const int b = static_cast<int>(std::lround(clamp01(c.b) * 255.0f));
    const int a = static_cast<int>(std::lround(clamp01(c.a) * 255.0f));
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X%02X", r, g, b, a);
    return std::string(buf);
}

int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool parse_hex_byte(const std::string& s, std::size_t pos, int& out) {
    if (pos + 1 >= s.size()) return false;
    const int hi = hex_nibble(s[pos]);
    const int lo = hex_nibble(s[pos + 1]);
    if (hi < 0 || lo < 0) return false;
    out = hi * 16 + lo;
    return true;
}

Color color_from_json(const nlohmann::json& j, const Color& fallback) {
    try {
        if (j.is_string()) {
            std::string s = j.get<std::string>();
            if (!s.empty() && s[0] == '#') s.erase(s.begin());
            if (s.size() == 6 || s.size() == 8) {
                int r = 0, g = 0, b = 0, a = 255;
                if (parse_hex_byte(s, 0, r) && parse_hex_byte(s, 2, g) &&
                    parse_hex_byte(s, 4, b) &&
                    (s.size() == 6 || parse_hex_byte(s, 6, a))) {
                    return Color{r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f};
                }
            }
        } else if (j.is_array()) {
            if (j.size() == 3 || j.size() == 4) {
                Color c{fallback};
                c.r = clamp01(j[0].get<float>());
                c.g = clamp01(j[1].get<float>());
                c.b = clamp01(j[2].get<float>());
                if (j.size() == 4) c.a = clamp01(j[3].get<float>());
                return c;
            }
        } else if (j.is_object()) {
            Color c{fallback};
            if (j.contains("r")) c.r = clamp01(j.value("r", c.r));
            if (j.contains("g")) c.g = clamp01(j.value("g", c.g));
            if (j.contains("b")) c.b = clamp01(j.value("b", c.b));
            if (j.contains("a")) c.a = clamp01(j.value("a", c.a));
            return c;
        }
    } catch (...) {
    }
    return fallback;
}

bool read_bool(const nlohmann::json& j, const char* key, bool fallback) {
    const auto it = j.find(key);
    if (it == j.end()) return fallback;
    try {
        if (it->is_boolean()) return it->get<bool>();
        if (it->is_number()) return it->get<double>() != 0.0;
    } catch (...) {
    }
    return fallback;
}

float read_float(const nlohmann::json& j, const char* key, float fallback, float lo, float hi) {
    const auto it = j.find(key);
    if (it == j.end()) return fallback;
    try {
        if (it->is_number()) return clampf(it->get<float>(), lo, hi);
    } catch (...) {
    }
    return fallback;
}

int read_int(const nlohmann::json& j, const char* key, int fallback, int lo, int hi) {
    const auto it = j.find(key);
    if (it == j.end()) return fallback;
    try {
        if (it->is_number()) {
            const double v = it->get<double>();
            return std::clamp(static_cast<int>(std::lround(v)), lo, hi);
        }
    } catch (...) {
    }
    return fallback;
}

std::uintptr_t read_uptr(const nlohmann::json& j, const char* key, std::uintptr_t fallback) {
    const auto it = j.find(key);
    if (it == j.end()) return fallback;
    try {
        if (it->is_number_unsigned()) return static_cast<std::uintptr_t>(it->get<std::uint64_t>());
        if (it->is_number_integer()) {
            const long long v = it->get<long long>();
            return v < 0 ? fallback : static_cast<std::uintptr_t>(v);
        }
        if (it->is_string()) {
            const std::string s = it->get<std::string>();
            char* end = nullptr;
            const unsigned long long v = std::strtoull(s.c_str(), &end, 0);
            if (end != s.c_str()) return static_cast<std::uintptr_t>(v);
        }
    } catch (...) {
    }
    return fallback;
}


Color read_color(const nlohmann::json& j, const char* key, const Color& fallback) {
    const auto it = j.find(key);
    if (it == j.end()) return fallback;
    return color_from_json(*it, fallback);
}

std::string box_style_to_string(BoxStyle style) {
    switch (style) {
        case BoxStyle::Full: return "full";
        case BoxStyle::Corner: return "corner";
        case BoxStyle::Dashed: return "dashed";
        case BoxStyle::Gradient: return "gradient";
    }
    return "full";
}

BoxStyle box_style_from_json(const nlohmann::json& j, BoxStyle fallback) {
    const auto it = j.find("box_style");
    if (it == j.end()) return fallback;
    try {
        if (it->is_number()) {
            const int v = std::clamp(it->get<int>(), 0, 3);
            return static_cast<BoxStyle>(v);
        }
        const std::string s = to_lower_ascii(it->get<std::string>());
        if (s == "corner") return BoxStyle::Corner;
        if (s == "dashed") return BoxStyle::Dashed;
        if (s == "gradient") return BoxStyle::Gradient;
        if (s == "full") return BoxStyle::Full;
    } catch (...) {
    }
    return fallback;
}

BarPosition bar_position_from_json(const nlohmann::json& j, BarPosition fallback) {
    const auto it = j.find("health_position");
    if (it == j.end()) return fallback;
    try {
        if (it->is_number()) return static_cast<BarPosition>(std::clamp(it->get<int>(), 0, 3));
        const std::string s = to_lower_ascii(it->get<std::string>());
        if (s == "right") return BarPosition::Right;
        if (s == "top") return BarPosition::Top;
        if (s == "bottom") return BarPosition::Bottom;
        if (s == "left") return BarPosition::Left;
    } catch (...) {
    }
    return fallback;
}

HealthColorMode health_mode_from_json(const nlohmann::json& j, HealthColorMode fallback) {
    const auto it = j.find("health_color_mode");
    if (it == j.end()) return fallback;
    try {
        if (it->is_number()) return static_cast<HealthColorMode>(std::clamp(it->get<int>(), 0, 1));
        const std::string s = to_lower_ascii(it->get<std::string>());
        if (s == "static") return HealthColorMode::Static;
        if (s == "dynamic") return HealthColorMode::Dynamic;
    } catch (...) {
    }
    return fallback;
}

WeaponMode weapon_mode_from_json(const nlohmann::json& j, WeaponMode fallback) {
    const auto it = j.find("weapon_mode");
    if (it == j.end()) return fallback;
    try {
        if (it->is_number()) return static_cast<WeaponMode>(std::clamp(it->get<int>(), 0, 1));
        const std::string s = to_lower_ascii(it->get<std::string>());
        if (s == "icon") return WeaponMode::Icon;
        if (s == "text") return WeaponMode::Text;
    } catch (...) {
    }
    return fallback;
}

DistanceFormat distance_format_from_json(const nlohmann::json& j, DistanceFormat fallback) {
    const auto it = j.find("distance_format");
    if (it == j.end()) return fallback;
    try {
        if (it->is_number()) return static_cast<DistanceFormat>(std::clamp(it->get<int>(), 0, 1));
        const std::string s = to_lower_ascii(it->get<std::string>());
        if (s == "ft" || s == "feet") return DistanceFormat::Feet;
        if (s == "m" || s == "meters") return DistanceFormat::Meters;
    } catch (...) {
    }
    return fallback;
}

SnaplineOrigin snapline_origin_from_json(const nlohmann::json& j, SnaplineOrigin fallback) {
    const auto it = j.find("snapline_origin");
    if (it == j.end()) return fallback;
    try {
        if (it->is_number()) return static_cast<SnaplineOrigin>(std::clamp(it->get<int>(), 0, 1));
        const std::string s = to_lower_ascii(it->get<std::string>());
        if (s == "center") return SnaplineOrigin::Center;
        if (s == "bottom") return SnaplineOrigin::Bottom;
    } catch (...) {
    }
    return fallback;
}

GradientMode gradient_mode_from_json(const nlohmann::json& j, GradientMode fallback) {
    const auto it = j.find("gradient_mode");
    if (it == j.end()) return fallback;
    try {
        if (it->is_number()) return static_cast<GradientMode>(std::clamp(it->get<int>(), 0, 2));
        const std::string s = to_lower_ascii(it->get<std::string>());
        if (s == "vertical") return GradientMode::Vertical;
        if (s == "horizontal") return GradientMode::Horizontal;
        if (s == "none") return GradientMode::None;
    } catch (...) {
    }
    return fallback;
}

const char* gradient_mode_to_string(GradientMode mode) {
    switch (mode) {
        case GradientMode::None: return "none";
        case GradientMode::Vertical: return "vertical";
        case GradientMode::Horizontal: return "horizontal";
    }
    return "none";
}

nlohmann::json config_to_json(const Config& cfg) {
    using nlohmann::json;
    json j;
    j["version"] = 1;

    j["enabled"] = cfg.enabled;
    j["team_check"] = cfg.team_check;
    j["visible_check"] = cfg.visible_check;
    j["dormant_check"] = cfg.dormant_check;
    j["ignore_dead"] = cfg.ignore_dead;
    j["max_distance"] = cfg.max_distance;
    j["stream_proof"] = cfg.stream_proof;

    j["enemy_color"] = color_to_hex(cfg.enemy_color);
    j["teammate_color"] = color_to_hex(cfg.teammate_color);
    j["visible_color"] = color_to_hex(cfg.visible_color);
    j["invisible_color"] = color_to_hex(cfg.invisible_color);
    j["color_mode_team"] = cfg.color_mode_team;
    j["invisible_opacity_scale"] = cfg.invisible_opacity_scale;

    j["box_enabled"] = cfg.box_enabled;
    j["box_style"] = box_style_to_string(cfg.box_style);
    j["box_thickness"] = cfg.box_thickness;
    j["box_radius"] = cfg.box_radius;
    j["box_width_scale"] = cfg.box_width_scale;
    j["box_color"] = color_to_hex(cfg.box_color);
    j["box_opacity"] = cfg.box_opacity;
    j["box_fill_opacity"] = cfg.box_fill_opacity;
    j["box_outline"] = cfg.box_outline;
    j["box_corner_length"] = cfg.box_corner_length;
    j["box_dash_length"] = cfg.box_dash_length;
    j["box_dash_gap"] = cfg.box_dash_gap;

    j["health_enabled"] = cfg.health_enabled;
    j["health_position"] = static_cast<int>(cfg.health_position);
    j["health_width"] = cfg.health_width;
    j["health_show_number"] = cfg.health_show_number;
    j["health_color_mode"] = static_cast<int>(cfg.health_color_mode);
    j["health_gradient"] = cfg.health_gradient;
    j["health_color"] = color_to_hex(cfg.health_color);
    j["health_opacity"] = cfg.health_opacity;

    j["armor_enabled"] = cfg.armor_enabled;
    j["armor_width"] = cfg.armor_width;
    j["armor_show_number"] = cfg.armor_show_number;
    j["armor_color"] = color_to_hex(cfg.armor_color);
    j["armor_opacity"] = cfg.armor_opacity;

    j["name_enabled"] = cfg.name_enabled;
    j["name_font_size"] = cfg.name_font_size;
    j["name_color"] = color_to_hex(cfg.name_color);
    j["name_opacity"] = cfg.name_opacity;
    j["text_shadow_enabled"] = cfg.text_shadow_enabled;
    j["shadow_offset"] = cfg.shadow_offset;
    j["shadow_color"] = color_to_hex(cfg.shadow_color);
    j["shadow_opacity"] = cfg.shadow_opacity;
    j["text_outline"] = cfg.text_outline;
    j["text_outline_thickness"] = cfg.text_outline_thickness;

    j["weapon_enabled"] = cfg.weapon_enabled;
    j["weapon_mode"] = static_cast<int>(cfg.weapon_mode);
    j["weapon_color"] = color_to_hex(cfg.weapon_color);
    j["weapon_opacity"] = cfg.weapon_opacity;

    j["distance_enabled"] = cfg.distance_enabled;
    j["distance_format"] = static_cast<int>(cfg.distance_format);
    j["distance_color"] = color_to_hex(cfg.distance_color);
    j["distance_opacity"] = cfg.distance_opacity;

    j["skeleton_enabled"] = cfg.skeleton_enabled;
    j["skeleton_thickness"] = cfg.skeleton_thickness;
    j["skeleton_color"] = color_to_hex(cfg.skeleton_color);
    j["skeleton_opacity"] = cfg.skeleton_opacity;
    j["skeleton_joints"] = cfg.skeleton_joints;

    j["head_circle_enabled"] = cfg.head_circle_enabled;
    j["head_circle_radius"] = cfg.head_circle_radius;
    j["head_circle_thickness"] = cfg.head_circle_thickness;
    j["head_circle_color"] = color_to_hex(cfg.head_circle_color);
    j["head_circle_opacity"] = cfg.head_circle_opacity;

    j["snapline_enabled"] = cfg.snapline_enabled;
    j["snapline_origin"] = static_cast<int>(cfg.snapline_origin);
    j["snapline_thickness"] = cfg.snapline_thickness;
    j["snapline_color"] = color_to_hex(cfg.snapline_color);
    j["snapline_opacity"] = cfg.snapline_opacity;

    j["arrows_enabled"] = cfg.arrows_enabled;
    j["arrows_size"] = cfg.arrows_size;
    j["arrows_show_distance"] = cfg.arrows_show_distance;
    j["arrow_color"] = color_to_hex(cfg.arrow_color);
    j["arrows_opacity"] = cfg.arrows_opacity;

    j["view_direction_enabled"] = cfg.view_direction_enabled;
    j["view_direction_length"] = cfg.view_direction_length;
    j["view_direction_color"] = color_to_hex(cfg.view_direction_color);
    j["view_direction_opacity"] = cfg.view_direction_opacity;

    j["fov_circle_enabled"] = cfg.fov_circle_enabled;
    j["fov_circle_radius"] = cfg.fov_circle_radius;
    j["fov_circle_thickness"] = cfg.fov_circle_thickness;
    j["fov_circle_color"] = color_to_hex(cfg.fov_circle_color);
    j["fov_circle_opacity"] = cfg.fov_circle_opacity;

    j["glow_enabled"] = cfg.glow_enabled;
    j["glow_intensity"] = cfg.glow_intensity;
    j["glow_layers"] = cfg.glow_layers;
    j["glow_spread"] = cfg.glow_spread;
    j["glow_pulse_speed"] = cfg.glow_pulse_speed;
    j["glow_color"] = color_to_hex(cfg.glow_color);
    j["glow_inherit_color"] = cfg.glow_inherit_color;
    j["glow_gradient"] = cfg.glow_gradient;
    j["glow_accent_color"] = color_to_hex(cfg.glow_accent_color);
    j["glow_opacity"] = cfg.glow_opacity;

    j["outline_color"] = color_to_hex(cfg.outline_color);
    j["outline_thickness"] = cfg.outline_thickness;
    j["gradient_mode"] = gradient_mode_to_string(cfg.gradient_mode);
    j["scanline_enabled"] = cfg.scanline_enabled;
    j["scanline_opacity"] = cfg.scanline_opacity;
    j["pulse_on_damage"] = cfg.pulse_on_damage;
    j["pulse_duration"] = cfg.pulse_duration;
    j["fade_speed"] = cfg.fade_speed;
    j["chromatic_aberration"] = cfg.chromatic_aberration;
    j["animation_speed"] = cfg.animation_speed;

    json offsets;
    offsets["dwEntityList"] = cfg.offsets.dwEntityList;
    offsets["dwViewMatrix"] = cfg.offsets.dwViewMatrix;
    offsets["dwLocalPlayerPawn"] = cfg.offsets.dwLocalPlayerPawn;
    offsets["m_iHealth"] = cfg.offsets.m_iHealth;
    offsets["m_iTeamNum"] = cfg.offsets.m_iTeamNum;
    offsets["m_lifeState"] = cfg.offsets.m_lifeState;
    offsets["m_bDormant"] = cfg.offsets.m_bDormant;
    offsets["m_pGameSceneNode"] = cfg.offsets.m_pGameSceneNode;
    offsets["m_vecAbsOrigin"] = cfg.offsets.m_vecAbsOrigin;
    offsets["m_hPlayerPawn"] = cfg.offsets.m_hPlayerPawn;
    offsets["m_iszPlayerName"] = cfg.offsets.m_iszPlayerName;
    offsets["m_ArmorValue"] = cfg.offsets.m_ArmorValue;
    offsets["m_vecViewOffset"] = cfg.offsets.m_vecViewOffset;
    offsets["m_angEyeAngles"] = cfg.offsets.m_angEyeAngles;
    offsets["m_entitySpottedState"] = cfg.offsets.m_entitySpottedState;
    offsets["m_bSpotted"] = cfg.offsets.m_bSpotted;
    offsets["m_pWeaponServices"] = cfg.offsets.m_pWeaponServices;
    offsets["m_hActiveWeapon"] = cfg.offsets.m_hActiveWeapon;
    offsets["m_iItemDefinitionIndex"] = cfg.offsets.m_iItemDefinitionIndex;
    offsets["m_modelState"] = cfg.offsets.m_modelState;
    offsets["m_boneArray"] = cfg.offsets.m_boneArray;
    offsets["bone_stride"] = cfg.offsets.bone_stride;
    offsets["head_bone"] = cfg.offsets.head_bone;
    j["offsets"] = offsets;
    return j;
}

void config_from_json(const nlohmann::json& j, Config& cfg) {
    if (!j.is_object()) return;
    cfg.enabled = read_bool(j, "enabled", cfg.enabled);
    cfg.team_check = read_bool(j, "team_check", cfg.team_check);
    cfg.visible_check = read_bool(j, "visible_check", cfg.visible_check);
    cfg.dormant_check = read_bool(j, "dormant_check", cfg.dormant_check);
    cfg.ignore_dead = read_bool(j, "ignore_dead", cfg.ignore_dead);
    cfg.max_distance = read_float(j, "max_distance", cfg.max_distance, 1.0f, 5000.0f);
    cfg.stream_proof = read_bool(j, "stream_proof", cfg.stream_proof);

    cfg.enemy_color = read_color(j, "enemy_color", cfg.enemy_color);
    cfg.teammate_color = read_color(j, "teammate_color", cfg.teammate_color);
    cfg.visible_color = read_color(j, "visible_color", cfg.visible_color);
    cfg.invisible_color = read_color(j, "invisible_color", cfg.invisible_color);
    cfg.color_mode_team = read_bool(j, "color_mode_team", cfg.color_mode_team);
    cfg.invisible_opacity_scale =
        read_float(j, "invisible_opacity_scale", cfg.invisible_opacity_scale, 0.0f, 1.0f);

    cfg.box_enabled = read_bool(j, "box_enabled", cfg.box_enabled);
    cfg.box_style = box_style_from_json(j, cfg.box_style);
    cfg.box_thickness = read_float(j, "box_thickness", cfg.box_thickness, 0.5f, 8.0f);
    cfg.box_radius = read_float(j, "box_radius", cfg.box_radius, 0.0f, 24.0f);
    cfg.box_width_scale = read_float(j, "box_width_scale", cfg.box_width_scale, 0.2f, 1.0f);
    cfg.box_color = read_color(j, "box_color", cfg.box_color);
    cfg.box_opacity = read_float(j, "box_opacity", cfg.box_opacity, 0.0f, 1.0f);
    cfg.box_fill_opacity = read_float(j, "box_fill_opacity", cfg.box_fill_opacity, 0.0f, 1.0f);
    cfg.box_outline = read_bool(j, "box_outline", cfg.box_outline);
    cfg.box_corner_length =
        read_float(j, "box_corner_length", cfg.box_corner_length, 0.05f, 0.5f);
    cfg.box_dash_length = read_float(j, "box_dash_length", cfg.box_dash_length, 2.0f, 30.0f);
    cfg.box_dash_gap = read_float(j, "box_dash_gap", cfg.box_dash_gap, 1.0f, 20.0f);

    cfg.health_enabled = read_bool(j, "health_enabled", cfg.health_enabled);
    cfg.health_position = bar_position_from_json(j, cfg.health_position);
    cfg.health_width = read_float(j, "health_width", cfg.health_width, 1.0f, 20.0f);
    cfg.health_show_number = read_bool(j, "health_show_number", cfg.health_show_number);
    cfg.health_color_mode = health_mode_from_json(j, cfg.health_color_mode);
    cfg.health_gradient = read_bool(j, "health_gradient", cfg.health_gradient);
    cfg.health_color = read_color(j, "health_color", cfg.health_color);
    cfg.health_opacity = read_float(j, "health_opacity", cfg.health_opacity, 0.0f, 1.0f);

    cfg.armor_enabled = read_bool(j, "armor_enabled", cfg.armor_enabled);
    cfg.armor_width = read_float(j, "armor_width", cfg.armor_width, 1.0f, 20.0f);
    cfg.armor_show_number = read_bool(j, "armor_show_number", cfg.armor_show_number);
    cfg.armor_color = read_color(j, "armor_color", cfg.armor_color);
    cfg.armor_opacity = read_float(j, "armor_opacity", cfg.armor_opacity, 0.0f, 1.0f);

    cfg.name_enabled = read_bool(j, "name_enabled", cfg.name_enabled);
    cfg.name_font_size = read_float(j, "name_font_size", cfg.name_font_size, 8.0f, 36.0f);
    cfg.name_color = read_color(j, "name_color", cfg.name_color);
    cfg.name_opacity = read_float(j, "name_opacity", cfg.name_opacity, 0.0f, 1.0f);
    cfg.text_shadow_enabled = read_bool(j, "text_shadow_enabled", cfg.text_shadow_enabled);
    cfg.shadow_offset = read_float(j, "shadow_offset", cfg.shadow_offset, 0.0f, 8.0f);
    cfg.shadow_color = read_color(j, "shadow_color", cfg.shadow_color);
    cfg.shadow_opacity = read_float(j, "shadow_opacity", cfg.shadow_opacity, 0.0f, 1.0f);
    cfg.text_outline = read_bool(j, "text_outline", cfg.text_outline);
    cfg.text_outline_thickness =
        read_float(j, "text_outline_thickness", cfg.text_outline_thickness, 0.0f, 4.0f);

    cfg.weapon_enabled = read_bool(j, "weapon_enabled", cfg.weapon_enabled);
    cfg.weapon_mode = weapon_mode_from_json(j, cfg.weapon_mode);
    cfg.weapon_color = read_color(j, "weapon_color", cfg.weapon_color);
    cfg.weapon_opacity = read_float(j, "weapon_opacity", cfg.weapon_opacity, 0.0f, 1.0f);

    cfg.distance_enabled = read_bool(j, "distance_enabled", cfg.distance_enabled);
    cfg.distance_format = distance_format_from_json(j, cfg.distance_format);
    cfg.distance_color = read_color(j, "distance_color", cfg.distance_color);
    cfg.distance_opacity = read_float(j, "distance_opacity", cfg.distance_opacity, 0.0f, 1.0f);

    cfg.skeleton_enabled = read_bool(j, "skeleton_enabled", cfg.skeleton_enabled);
    cfg.skeleton_thickness =
        read_float(j, "skeleton_thickness", cfg.skeleton_thickness, 0.5f, 6.0f);
    cfg.skeleton_color = read_color(j, "skeleton_color", cfg.skeleton_color);
    cfg.skeleton_opacity = read_float(j, "skeleton_opacity", cfg.skeleton_opacity, 0.0f, 1.0f);
    cfg.skeleton_joints = read_bool(j, "skeleton_joints", cfg.skeleton_joints);

    cfg.head_circle_enabled = read_bool(j, "head_circle_enabled", cfg.head_circle_enabled);
    cfg.head_circle_radius =
        read_float(j, "head_circle_radius", cfg.head_circle_radius, 2.0f, 40.0f);
    cfg.head_circle_thickness =
        read_float(j, "head_circle_thickness", cfg.head_circle_thickness, 0.5f, 8.0f);
    cfg.head_circle_color = read_color(j, "head_circle_color", cfg.head_circle_color);
    cfg.head_circle_opacity =
        read_float(j, "head_circle_opacity", cfg.head_circle_opacity, 0.0f, 1.0f);

    cfg.snapline_enabled = read_bool(j, "snapline_enabled", cfg.snapline_enabled);
    cfg.snapline_origin = snapline_origin_from_json(j, cfg.snapline_origin);
    cfg.snapline_thickness =
        read_float(j, "snapline_thickness", cfg.snapline_thickness, 0.5f, 6.0f);
    cfg.snapline_color = read_color(j, "snapline_color", cfg.snapline_color);
    cfg.snapline_opacity = read_float(j, "snapline_opacity", cfg.snapline_opacity, 0.0f, 1.0f);

    cfg.arrows_enabled = read_bool(j, "arrows_enabled", cfg.arrows_enabled);
    cfg.arrows_size = read_float(j, "arrows_size", cfg.arrows_size, 4.0f, 40.0f);
    cfg.arrows_show_distance =
        read_bool(j, "arrows_show_distance", cfg.arrows_show_distance);
    cfg.arrow_color = read_color(j, "arrow_color", cfg.arrow_color);
    cfg.arrows_opacity = read_float(j, "arrows_opacity", cfg.arrows_opacity, 0.0f, 1.0f);

    cfg.view_direction_enabled =
        read_bool(j, "view_direction_enabled", cfg.view_direction_enabled);
    cfg.view_direction_length =
        read_float(j, "view_direction_length", cfg.view_direction_length, 5.0f, 500.0f);
    cfg.view_direction_color = read_color(j, "view_direction_color", cfg.view_direction_color);
    cfg.view_direction_opacity =
        read_float(j, "view_direction_opacity", cfg.view_direction_opacity, 0.0f, 1.0f);

    cfg.fov_circle_enabled = read_bool(j, "fov_circle_enabled", cfg.fov_circle_enabled);
    cfg.fov_circle_radius =
        read_float(j, "fov_circle_radius", cfg.fov_circle_radius, 10.0f, 2000.0f);
    cfg.fov_circle_thickness =
        read_float(j, "fov_circle_thickness", cfg.fov_circle_thickness, 0.5f, 8.0f);
    cfg.fov_circle_color = read_color(j, "fov_circle_color", cfg.fov_circle_color);
    cfg.fov_circle_opacity =
        read_float(j, "fov_circle_opacity", cfg.fov_circle_opacity, 0.0f, 1.0f);

    cfg.glow_enabled = read_bool(j, "glow_enabled", cfg.glow_enabled);
    cfg.glow_intensity = read_float(j, "glow_intensity", cfg.glow_intensity, 0.0f, 100.0f);
    cfg.glow_layers = read_int(j, "glow_layers", cfg.glow_layers, 4, 16);
    cfg.glow_spread = read_float(j, "glow_spread", cfg.glow_spread, 0.0f, 32.0f);
    cfg.glow_pulse_speed = read_float(j, "glow_pulse_speed", cfg.glow_pulse_speed, 0.0f, 8.0f);
    cfg.glow_color = read_color(j, "glow_color", cfg.glow_color);
    cfg.glow_inherit_color = read_bool(j, "glow_inherit_color", cfg.glow_inherit_color);
    cfg.glow_gradient = read_bool(j, "glow_gradient", cfg.glow_gradient);
    cfg.glow_accent_color = read_color(j, "glow_accent_color", cfg.glow_accent_color);
    cfg.glow_opacity = read_float(j, "glow_opacity", cfg.glow_opacity, 0.0f, 1.0f);

    cfg.outline_color = read_color(j, "outline_color", cfg.outline_color);
    cfg.outline_thickness = read_float(j, "outline_thickness", cfg.outline_thickness, 0.0f, 8.0f);
    cfg.gradient_mode = gradient_mode_from_json(j, cfg.gradient_mode);
    cfg.scanline_enabled = read_bool(j, "scanline_enabled", cfg.scanline_enabled);
    cfg.scanline_opacity = read_float(j, "scanline_opacity", cfg.scanline_opacity, 0.0f, 1.0f);
    cfg.pulse_on_damage = read_bool(j, "pulse_on_damage", cfg.pulse_on_damage);
    cfg.pulse_duration = read_float(j, "pulse_duration", cfg.pulse_duration, 0.05f, 2.0f);
    cfg.fade_speed = read_float(j, "fade_speed", cfg.fade_speed, 0.01f, 5.0f);
    cfg.chromatic_aberration =
        read_bool(j, "chromatic_aberration", cfg.chromatic_aberration);
    cfg.animation_speed = read_float(j, "animation_speed", cfg.animation_speed, 0.1f, 4.0f);

    const auto off_it = j.find("offsets");
    if (off_it != j.end() && off_it->is_object()) {
        const nlohmann::json& o = *off_it;
        cfg.offsets.dwEntityList = read_uptr(o, "dwEntityList", cfg.offsets.dwEntityList);
        cfg.offsets.dwViewMatrix = read_uptr(o, "dwViewMatrix", cfg.offsets.dwViewMatrix);
        cfg.offsets.dwLocalPlayerPawn =
            read_uptr(o, "dwLocalPlayerPawn", cfg.offsets.dwLocalPlayerPawn);
        cfg.offsets.m_iHealth = read_uptr(o, "m_iHealth", cfg.offsets.m_iHealth);
        cfg.offsets.m_iTeamNum = read_uptr(o, "m_iTeamNum", cfg.offsets.m_iTeamNum);
        cfg.offsets.m_lifeState = read_uptr(o, "m_lifeState", cfg.offsets.m_lifeState);
        cfg.offsets.m_bDormant = read_uptr(o, "m_bDormant", cfg.offsets.m_bDormant);
        cfg.offsets.m_pGameSceneNode =
            read_uptr(o, "m_pGameSceneNode", cfg.offsets.m_pGameSceneNode);
        cfg.offsets.m_vecAbsOrigin =
            read_uptr(o, "m_vecAbsOrigin", cfg.offsets.m_vecAbsOrigin);
        cfg.offsets.m_hPlayerPawn = read_uptr(o, "m_hPlayerPawn", cfg.offsets.m_hPlayerPawn);
        cfg.offsets.m_iszPlayerName =
            read_uptr(o, "m_iszPlayerName", cfg.offsets.m_iszPlayerName);
        cfg.offsets.m_ArmorValue = read_uptr(o, "m_ArmorValue", cfg.offsets.m_ArmorValue);
        cfg.offsets.m_vecViewOffset =
            read_uptr(o, "m_vecViewOffset", cfg.offsets.m_vecViewOffset);
        cfg.offsets.m_angEyeAngles =
            read_uptr(o, "m_angEyeAngles", cfg.offsets.m_angEyeAngles);
        cfg.offsets.m_entitySpottedState =
            read_uptr(o, "m_entitySpottedState", cfg.offsets.m_entitySpottedState);
        cfg.offsets.m_bSpotted = read_uptr(o, "m_bSpotted", cfg.offsets.m_bSpotted);
        cfg.offsets.m_pWeaponServices =
            read_uptr(o, "m_pWeaponServices", cfg.offsets.m_pWeaponServices);
        cfg.offsets.m_hActiveWeapon =
            read_uptr(o, "m_hActiveWeapon", cfg.offsets.m_hActiveWeapon);
        cfg.offsets.m_iItemDefinitionIndex =
            read_uptr(o, "m_iItemDefinitionIndex", cfg.offsets.m_iItemDefinitionIndex);
        cfg.offsets.m_modelState = read_uptr(o, "m_modelState", cfg.offsets.m_modelState);
        cfg.offsets.m_boneArray = read_uptr(o, "m_boneArray", cfg.offsets.m_boneArray);
        cfg.offsets.bone_stride = read_uptr(o, "bone_stride", cfg.offsets.bone_stride);
        cfg.offsets.head_bone = read_int(o, "head_bone", cfg.offsets.head_bone, 0, 30);
    }
}

// ---------------------------------------------------------------------------
// Neon drawing helpers (ImGui background draw list)
// ---------------------------------------------------------------------------
struct BoxRect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
};

Color resolve_target_color(const Color& element_color, bool teammate, bool visible,
                           const Config& cfg) {
    Color base = cfg.color_mode_team
                     ? (teammate ? cfg.teammate_color : cfg.enemy_color)
                     : element_color;
    if (cfg.visible_check) {
        base = visible ? mix_color(base, cfg.visible_color, 0.45f)
                       : mix_color(base, cfg.invisible_color, 0.65f);
    }
    return base;
}

Color health_color_for(float pct, const Config& cfg) {
    if (cfg.health_color_mode == HealthColorMode::Static) return cfg.health_color;
    pct = clamp01(pct);
    const Color red{1.0f, 0.12f, 0.12f, 1.0f};
    const Color yellow{1.0f, 0.84f, 0.16f, 1.0f};
    const Color green{0.25f, 1.0f, 0.35f, 1.0f};
    if (pct <= 0.5f) return mix_color(red, yellow, pct / 0.5f);
    return mix_color(yellow, green, (pct - 0.5f) / 0.5f);
}

float glow_pulse_value(float time, const Config& cfg) {
    const float speed = std::max(0.01f, cfg.animation_speed);
    return 0.86f + 0.14f * std::sin(time * cfg.glow_pulse_speed * speed * 2.0f * kPi);
}

float glow_strength(const Config& cfg, float time, float boost) {
    if (!cfg.glow_enabled || cfg.glow_intensity <= 0.0f || cfg.glow_spread <= 0.0f) {
        return 0.0f;
    }
    return clamp01(cfg.glow_intensity / 100.0f) * clamp01(cfg.glow_opacity) *
           glow_pulse_value(time, cfg) * boost;
}

Color glow_color_for(const Config& cfg, const Color& base, float layer_t) {
    Color g = cfg.glow_inherit_color ? base : cfg.glow_color;
    if (!cfg.glow_inherit_color) g.a = cfg.glow_color.a;
    if (cfg.glow_gradient) g = mix_color(g, cfg.glow_accent_color, clamp01(layer_t));
    return g;
}

void draw_glow_rect(ImDrawList* dl, const Config& cfg, const ImVec2& mn, const ImVec2& mx,
                    float rounding, const Color& base, float alpha_mul, float boost,
                    float time) {
    const float strength = glow_strength(cfg, time, boost);
    if (strength <= 0.004f || alpha_mul <= 0.001f) return;
    const int layers = std::clamp(cfg.glow_layers, 4, 16);
    for (int i = layers; i >= 1; --i) {
        const float t = static_cast<float>(i) / static_cast<float>(layers);
        Color gc = glow_color_for(cfg, base, t);
        gc.a = clamp01(gc.a * strength * alpha_mul * (1.0f - t) * (1.0f - t) * 0.42f);
        if (gc.a <= 0.003f) continue;
        const float expand = cfg.glow_spread * t;
        const float thick = std::max(1.0f, 1.0f + cfg.glow_spread * 0.35f * (1.0f - t));
        dl->AddRect(ImVec2(mn.x - expand, mn.y - expand), ImVec2(mx.x + expand, mx.y + expand),
                    col_u32(gc), std::max(0.0f, rounding + expand * 0.4f), 0, thick);
    }
}

void draw_glow_line(ImDrawList* dl, const Config& cfg, const ImVec2& a, const ImVec2& b,
                    float thickness, const Color& base, float alpha_mul, float boost,
                    float time) {
    const float strength = glow_strength(cfg, time, boost);
    if (strength <= 0.004f || alpha_mul <= 0.001f) return;
    const int layers = std::clamp(cfg.glow_layers, 4, 16);
    for (int i = layers; i >= 1; --i) {
        const float t = static_cast<float>(i) / static_cast<float>(layers);
        Color gc = glow_color_for(cfg, base, t);
        gc.a = clamp01(gc.a * strength * alpha_mul * (1.0f - t) * (1.0f - t) * 0.38f);
        if (gc.a <= 0.003f) continue;
        const float thick = thickness + cfg.glow_spread * t * 0.75f;
        dl->AddLine(a, b, col_u32(gc), std::max(1.0f, thick));
    }
}

void draw_glow_circle(ImDrawList* dl, const Config& cfg, const ImVec2& center, float radius,
                      float thickness, const Color& base, float alpha_mul, float boost,
                      float time) {
    const float strength = glow_strength(cfg, time, boost);
    if (strength <= 0.004f || alpha_mul <= 0.001f) return;
    const int layers = std::clamp(cfg.glow_layers, 4, 16);
    for (int i = layers; i >= 1; --i) {
        const float t = static_cast<float>(i) / static_cast<float>(layers);
        Color gc = glow_color_for(cfg, base, t);
        gc.a = clamp01(gc.a * strength * alpha_mul * (1.0f - t) * (1.0f - t) * 0.40f);
        if (gc.a <= 0.003f) continue;
        const float r = radius + cfg.glow_spread * t;
        const float thick = std::max(1.0f, thickness + cfg.glow_spread * 0.35f * (1.0f - t));
        dl->AddCircle(center, r, col_u32(gc), 48, thick);
    }
}

void draw_glow_text(ImDrawList* dl, ImFont* font, const Config& cfg, const std::string& text,
                    const ImVec2& pos, float size, const Color& base, float alpha_mul,
                    float boost, float time) {
    const float strength = glow_strength(cfg, time, boost);
    if (strength <= 0.004f || alpha_mul <= 0.001f || font == nullptr || text.empty()) return;
    const float radius = std::max(1.0f, cfg.glow_spread * 0.45f);
    Color gc = glow_color_for(cfg, base, 0.5f);
    gc.a = clamp01(gc.a * strength * alpha_mul * 0.13f);
    if (gc.a <= 0.003f) return;
    const ImU32 col = col_u32(gc);
    for (int ring = 1; ring <= 2; ++ring) {
        const float r = radius * static_cast<float>(ring) * 0.7f;
        for (int k = 0; k < 8; ++k) {
            const float angle = static_cast<float>(k) * (2.0f * kPi / 8.0f);
            const float ox = std::cos(angle) * r;
            const float oy = std::sin(angle) * r;
            dl->AddText(font, size, ImVec2(pos.x + ox, pos.y + oy), col, text.c_str());
        }
    }
}

void draw_glow_triangle(ImDrawList* dl, const Config& cfg, const ImVec2& a, const ImVec2& b,
                        const ImVec2& c, const Color& base, float alpha_mul, float boost,
                        float time, float size) {
    const float strength = glow_strength(cfg, time, boost);
    if (strength <= 0.004f || alpha_mul <= 0.001f) return;
    const int layers = std::clamp(cfg.glow_layers, 4, 16);
    const ImVec2 center{(a.x + b.x + c.x) / 3.0f, (a.y + b.y + c.y) / 3.0f};
    for (int i = layers; i >= 1; --i) {
        const float t = static_cast<float>(i) / static_cast<float>(layers);
        Color gc = glow_color_for(cfg, base, t);
        gc.a = clamp01(gc.a * strength * alpha_mul * (1.0f - t) * (1.0f - t) * 0.42f);
        if (gc.a <= 0.003f) continue;
        const float scale = 1.0f + (cfg.glow_spread * t) / std::max(4.0f, size);
        auto grow = [&](const ImVec2& v) {
            return ImVec2(center.x + (v.x - center.x) * scale,
                          center.y + (v.y - center.y) * scale);
        };
        dl->AddTriangleFilled(grow(a), grow(b), grow(c), col_u32(gc));
    }
}

void draw_scanlines_rect(ImDrawList* dl, const Config& cfg, const ImVec2& mn, const ImVec2& mx,
                         float fade) {
    if (!cfg.scanline_enabled || cfg.scanline_opacity <= 0.0f || fade <= 0.001f) return;
    const float w = mx.x - mn.x;
    const float h = mx.y - mn.y;
    if (w <= 1.0f || h <= 2.0f) return;
    dl->PushClipRect(mn, mx, true);
    const float alpha = clamp01(cfg.scanline_opacity * fade);
    const ImU32 dark = IM_COL32(0, 0, 0, static_cast<int>(std::lround(alpha * 150.0f)));
    const ImU32 accent = IM_COL32(255, 26, 26, static_cast<int>(std::lround(alpha * 60.0f)));
    for (float y = mn.y; y < mx.y; y += 3.0f) {
        const float py = std::floor(y) + 0.5f;
        dl->AddLine(ImVec2(mn.x, py), ImVec2(mx.x, py), dark, 1.0f);
        dl->AddLine(ImVec2(mn.x, py + 1.0f), ImVec2(mx.x, py + 1.0f), accent, 1.0f);
    }
    dl->PopClipRect();
}

void draw_text_styled(ImDrawList* dl, ImFont* font, const Config& cfg, const std::string& text,
                      const ImVec2& pos, float size, const Color& color, float opacity,
                      float fade, float glow_boost, float time) {
    if (dl == nullptr || font == nullptr || text.empty() || size <= 0.0f) return;
    const float alpha_mul = clamp01(opacity) * clamp01(fade);
    if (alpha_mul <= 0.001f) return;

    if (cfg.text_shadow_enabled && cfg.shadow_opacity > 0.0f) {
        Color sc = cfg.shadow_color;
        sc.a = clamp01(sc.a * cfg.shadow_opacity * alpha_mul);
        dl->AddText(font, size,
                    ImVec2(pos.x + cfg.shadow_offset, pos.y + cfg.shadow_offset), col_u32(sc),
                    text.c_str());
    }
    if (cfg.text_outline && cfg.text_outline_thickness > 0.0f) {
        Color oc = cfg.outline_color;
        oc.a = clamp01(oc.a * alpha_mul * 0.9f);
        const float t = cfg.text_outline_thickness;
        for (int oy = -1; oy <= 1; ++oy) {
            for (int ox = -1; ox <= 1; ++ox) {
                if (ox == 0 && oy == 0) continue;
                dl->AddText(font, size, ImVec2(pos.x + ox * t, pos.y + oy * t), col_u32(oc),
                            text.c_str());
            }
        }
    }
    if (cfg.glow_enabled) {
        draw_glow_text(dl, font, cfg, text, pos, size, color, alpha_mul, glow_boost, time);
    }
    Color c = apply_alpha(color, alpha_mul);
    dl->AddText(font, size, pos, col_u32(c), text.c_str());
}

void draw_text_centered(ImDrawList* dl, ImFont* font, const Config& cfg, const std::string& text,
                        float center_x, float y, float size, const Color& color, float opacity,
                        float fade, float glow_boost, float time) {
    if (dl == nullptr || font == nullptr || text.empty() || size <= 0.0f) return;
    const ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text.c_str());
    const ImVec2 pos{center_x - ts.x * 0.5f, y};
    draw_text_styled(dl, font, cfg, text, pos, size, color, opacity, fade, glow_boost, time);
}

ImVec2 text_size(ImFont* font, float size, const std::string& text) {
    if (font == nullptr || text.empty() || size <= 0.0f) return ImVec2{0.0f, 0.0f};
    return font->CalcTextSizeA(size, FLT_MAX, 0.0f, text.c_str());
}

Color gradient_color_at(const ImVec2& p, const ImVec2& mn, const ImVec2& mx, const Color& a,
                        const Color& b, GradientMode mode) {
    if (mode == GradientMode::None) return a;
    float t = 0.0f;
    if (mode == GradientMode::Horizontal) {
        const float w = std::max(1.0f, mx.x - mn.x);
        t = clamp01((p.x - mn.x) / w);
    } else {
        const float h = std::max(1.0f, mx.y - mn.y);
        t = clamp01((p.y - mn.y) / h);
    }
    return mix_color(a, b, t);
}

void draw_gradient_line(ImDrawList* dl, const ImVec2& p0, const ImVec2& p1, const Color& c0,
                        const Color& c1, float thickness, int segments = 12) {
    if (dl == nullptr || segments < 1) return;
    for (int i = 0; i < segments; ++i) {
        const float t0 = static_cast<float>(i) / static_cast<float>(segments);
        const float t1 = static_cast<float>(i + 1) / static_cast<float>(segments);
        const ImVec2 a{p0.x + (p1.x - p0.x) * t0, p0.y + (p1.y - p0.y) * t0};
        const ImVec2 b{p0.x + (p1.x - p0.x) * t1, p0.y + (p1.y - p0.y) * t1};
        dl->AddLine(a, b, col_u32(mix_color(c0, c1, (t0 + t1) * 0.5f)), thickness);
    }
}

void draw_gradient_rect_border(ImDrawList* dl, const ImVec2& mn, const ImVec2& mx,
                               const Color& top_left, const Color& bottom_right, float thickness,
                               GradientMode mode) {
    if (dl == nullptr || thickness <= 0.0f) return;
    if (mode == GradientMode::None) mode = GradientMode::Vertical;
    const ImVec2 tl = mn;
    const ImVec2 tr{mx.x, mn.y};
    const ImVec2 br = mx;
    const ImVec2 bl{mn.x, mx.y};
    auto edge = [&](const ImVec2& a, const ImVec2& b) {
        constexpr int kSegments = 16;
        for (int i = 0; i < kSegments; ++i) {
            const float t0 = static_cast<float>(i) / kSegments;
            const float t1 = static_cast<float>(i + 1) / kSegments;
            const ImVec2 p0{a.x + (b.x - a.x) * t0, a.y + (b.y - a.y) * t0};
            const ImVec2 p1{a.x + (b.x - a.x) * t1, a.y + (b.y - a.y) * t1};
            const ImVec2 mid{(p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f};
            dl->AddLine(p0, p1,
                        col_u32(gradient_color_at(mid, mn, mx, top_left, bottom_right, mode)),
                        thickness);
        }
    };
    edge(tl, tr);
    edge(tr, br);
    edge(br, bl);
    edge(bl, tl);
}

void draw_dashed_line(ImDrawList* dl, const ImVec2& a, const ImVec2& b, float dash, float gap,
                      float thickness, const Color& c0, const Color& c1, GradientMode mode,
                      const ImVec2& mn, const ImVec2& mx) {
    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len < 0.5f) return;
    dash = std::max(1.0f, dash);
    gap = std::max(0.5f, gap);
    const float ux = dx / len;
    const float uy = dy / len;
    for (float pos = 0.0f; pos < len; pos += dash + gap) {
        const float end = std::min(len, pos + dash);
        const ImVec2 p0{a.x + ux * pos, a.y + uy * pos};
        const ImVec2 p1{a.x + ux * end, a.y + uy * end};
        const ImVec2 mid{(p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f};
        dl->AddLine(p0, p1,
                    col_u32(gradient_color_at(mid, mn, mx, c0, c1, mode)), thickness);
    }
}

// ---------------------------------------------------------------------------
// ESP element renderers
// ---------------------------------------------------------------------------
void draw_snapline(ImDrawList* dl, ImFont* /*font*/, const Config& cfg, const BoxRect& box,
                   const ImVec2& target, const Color& color, float opacity, float fade,
                   float glow_boost, float time) {
    if (!cfg.snapline_enabled || opacity <= 0.0f) return;
    ImVec2 origin;
    if (cfg.snapline_origin == SnaplineOrigin::Bottom) {
        origin = ImVec2{ImGui::GetIO().DisplaySize.x * 0.5f, ImGui::GetIO().DisplaySize.y};
    } else {
        origin = ImVec2{ImGui::GetIO().DisplaySize.x * 0.5f, ImGui::GetIO().DisplaySize.y * 0.5f};
    }
    (void)box;
    if (fade <= 0.001f) return;
    draw_glow_line(dl, cfg, origin, target, cfg.snapline_thickness, color, opacity * fade,
                   glow_boost, time);
    if (cfg.chromatic_aberration) {
        Color red{1.0f, 0.0f, 0.0f, 0.35f * fade};
        Color blue{0.0f, 0.35f, 1.0f, 0.30f * fade};
        dl->AddLine(ImVec2(origin.x - 1.5f, origin.y), ImVec2(target.x - 1.5f, target.y),
                    col_u32(apply_alpha(red, opacity)), cfg.snapline_thickness);
        dl->AddLine(ImVec2(origin.x + 1.5f, origin.y), ImVec2(target.x + 1.5f, target.y),
                    col_u32(apply_alpha(blue, opacity)), cfg.snapline_thickness);
    }
    Color main = apply_alpha(color, opacity * fade);
    dl->AddLine(origin, target, col_u32(main), cfg.snapline_thickness);
}

void draw_box_esp(ImDrawList* dl, const Config& cfg, const BoxRect& box, const Color& target_color,
                  float opacity, float fade, float glow_boost, float time) {
    if (!cfg.box_enabled || opacity <= 0.0f || fade <= 0.001f) return;
    const float bg = clamp01(opacity * fade);
    const Color box_color = apply_alpha(target_color, bg);
    if (box_color.a <= 0.001f) return;
    const ImVec2 mn{box.x, box.y};
    const ImVec2 mx{box.x + box.w, box.y + box.h};
    if (box.w <= 1.0f || box.h <= 1.0f) return;

    // Glow is drawn beneath all geometry.
    draw_glow_rect(dl, cfg, mn, mx, cfg.box_radius, target_color, opacity * fade, glow_boost,
                   time);

    // Subtle inner fill.
    if (cfg.box_fill_opacity > 0.0f) {
        const float fa = clamp01(cfg.box_fill_opacity) * bg;
        if (cfg.gradient_mode != GradientMode::None) {
            Color a = box_color;
            Color b = cfg.glow_gradient ? cfg.glow_accent_color : scale_rgb(box_color, 0.5f);
            a.a = clamp01(box_color.a * fa);
            b.a = clamp01(box_color.a * fa);
            if (cfg.gradient_mode == GradientMode::Horizontal) {
                dl->AddRectFilledMultiColor(mn, mx, col_u32(a), col_u32(b), col_u32(b),
                                            col_u32(a));
            } else {
                dl->AddRectFilledMultiColor(mn, mx, col_u32(a), col_u32(a), col_u32(b),
                                            col_u32(b));
            }
        } else {
            dl->AddRectFilled(mn, mx, col_u32(apply_alpha(box_color, fa)), cfg.box_radius);
        }
    }

    // Outer outline.
    if (cfg.box_outline && cfg.outline_thickness > 0.0f) {
        const float ot = cfg.outline_thickness;
        const ImVec2 omn{mn.x - ot * 0.5f, mn.y - ot * 0.5f};
        const ImVec2 omx{mx.x + ot * 0.5f, mx.y + ot * 0.5f};
        Color oc = cfg.outline_color;
        oc.a = clamp01(oc.a * bg);
        dl->AddRect(omn, omx, col_u32(oc), cfg.box_radius + ot * 0.5f, 0, ot);
    }

    // Chromatic aberration copies.
    if (cfg.chromatic_aberration) {
        Color red{1.0f, 0.0f, 0.0f, clamp01(0.35f * bg)};
        Color blue{0.0f, 0.35f, 1.0f, clamp01(0.30f * bg)};
        dl->AddRect(ImVec2(mn.x - 1.5f, mn.y), ImVec2(mx.x - 1.5f, mx.y + 1.5f), col_u32(red),
                    cfg.box_radius, 0, cfg.box_thickness);
        dl->AddRect(ImVec2(mn.x + 1.5f, mn.y + 1.5f), ImVec2(mx.x + 1.5f, mx.y), col_u32(blue),
                    cfg.box_radius, 0, cfg.box_thickness);
    }

    const Color accent2 = cfg.glow_gradient ? mix_color(box_color, cfg.glow_accent_color, 0.75f)
                                             : scale_rgb(box_color, 0.65f);
    const BoxStyle style = cfg.box_style;
    if (style == BoxStyle::Full || style == BoxStyle::Gradient) {
        const GradientMode mode =
            style == BoxStyle::Gradient && cfg.gradient_mode == GradientMode::None
                ? GradientMode::Vertical
                : cfg.gradient_mode;
        if (mode == GradientMode::None) {
            dl->AddRect(mn, mx, col_u32(box_color), cfg.box_radius, 0, cfg.box_thickness);
        } else {
            draw_gradient_rect_border(dl, mn, mx, box_color, accent2, cfg.box_thickness, mode);
            if (cfg.box_radius > 0.5f && cfg.box_thickness <= 2.0f) {
                // Keep a soft rounded hint at the corners.
                dl->AddRect(mn, mx, IM_COL32(0, 0, 0, 0), cfg.box_radius, 0, 1.0f);
            }
        }
    } else if (style == BoxStyle::Corner) {
        const float len = clampf(cfg.box_corner_length, 0.05f, 0.5f) * std::min(box.w, box.h);
        const float t = cfg.box_thickness;
        const GradientMode mode = cfg.gradient_mode;
        auto corner_line = [&](const ImVec2& a, const ImVec2& b) {
            if (mode == GradientMode::None) {
                dl->AddLine(a, b, col_u32(box_color), t);
            } else {
                const ImVec2 mid{(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f};
                draw_gradient_line(dl, a, b, gradient_color_at(a, mn, mx, box_color, accent2, mode),
                                   gradient_color_at(b, mn, mx, box_color, accent2, mode), t, 4);
                (void)mid;
            }
        };
        corner_line(mn, ImVec2(mn.x + len, mn.y));
        corner_line(mn, ImVec2(mn.x, mn.y + len));
        corner_line(ImVec2(mx.x - len, mn.y), ImVec2(mx.x, mn.y));
        corner_line(ImVec2(mx.x, mn.y), ImVec2(mx.x, mn.y + len));
        corner_line(ImVec2(mn.x, mx.y - len), ImVec2(mn.x, mx.y));
        corner_line(ImVec2(mn.x, mx.y), ImVec2(mn.x + len, mx.y));
        corner_line(ImVec2(mx.x - len, mx.y), mx);
        corner_line(ImVec2(mx.x, mx.y - len), mx);
    } else if (style == BoxStyle::Dashed) {
        const float t = cfg.box_thickness;
        const GradientMode mode = cfg.gradient_mode;
        draw_dashed_line(dl, mn, ImVec2(mx.x, mn.y), cfg.box_dash_length, cfg.box_dash_gap, t,
                         box_color, accent2, mode, mn, mx);
        draw_dashed_line(dl, ImVec2(mx.x, mn.y), mx, cfg.box_dash_length, cfg.box_dash_gap, t,
                         box_color, accent2, mode, mn, mx);
        draw_dashed_line(dl, mx, ImVec2(mn.x, mx.y), cfg.box_dash_length, cfg.box_dash_gap, t,
                         box_color, accent2, mode, mn, mx);
        draw_dashed_line(dl, ImVec2(mn.x, mx.y), mn, cfg.box_dash_length, cfg.box_dash_gap, t,
                         box_color, accent2, mode, mn, mx);
    }

    if (cfg.scanline_enabled) draw_scanlines_rect(dl, cfg, mn, mx, fade);
}

void draw_bar_esp(ImDrawList* dl, ImFont* font, const Config& cfg, const BoxRect& box,
                  BarPosition position, float width, float extra_offset, float pct,
                  const Color& color, float opacity, float fade, bool show_number,
                  const std::string& number_text, bool is_health, float glow_boost, float time) {
    if (opacity <= 0.0f || fade <= 0.001f) return;
    pct = clamp01(pct);
    width = std::max(1.0f, width);
    const float gap = 5.0f;
    ImVec2 slot_min;
    ImVec2 slot_max;
    if (position == BarPosition::Left) {
        const float x1 = box.x - gap - extra_offset - width;
        slot_min = ImVec2{x1, box.y};
        slot_max = ImVec2{x1 + width, box.y + box.h};
    } else if (position == BarPosition::Right) {
        const float x1 = box.x + box.w + gap + extra_offset;
        slot_min = ImVec2{x1, box.y};
        slot_max = ImVec2{x1 + width, box.y + box.h};
    } else if (position == BarPosition::Top) {
        const float y1 = box.y - gap - extra_offset - width;
        slot_min = ImVec2{box.x, y1};
        slot_max = ImVec2{box.x + box.w, y1 + width};
    } else {
        const float y1 = box.y + box.h + gap + extra_offset;
        slot_min = ImVec2{box.x, y1};
        slot_max = ImVec2{box.x + box.w, y1 + width};
    }

    const float slot_alpha = clamp01(0.55f * opacity * fade);
    dl->AddRectFilled(slot_min, slot_max, IM_COL32(6, 3, 3, static_cast<int>(slot_alpha * 255.0f)));
    Color outline = cfg.outline_color;
    outline.a = clamp01(outline.a * 0.55f * opacity * fade);
    dl->AddRect(slot_min, slot_max, col_u32(outline), 0.0f, 0, 1.0f);

    ImVec2 fill_min = slot_min;
    ImVec2 fill_max = slot_max;
    if (position == BarPosition::Left || position == BarPosition::Right) {
        fill_min.y = slot_max.y - (slot_max.y - slot_min.y) * pct;
    } else {
        fill_max.x = slot_min.x + (slot_max.x - slot_min.x) * pct;
    }
    if (fill_max.x <= fill_min.x + 0.01f || fill_max.y <= fill_min.y + 0.01f) {
        return;
    }

    const Color base = apply_alpha(color, opacity * fade);
    const float bg = clamp01(opacity * fade);
    draw_glow_rect(dl, cfg, fill_min, fill_max, 1.0f, color, bg, glow_boost, time);

    const bool horizontal_fill =
        (position == BarPosition::Left || position == BarPosition::Right);
    const bool use_gradient =
        cfg.gradient_mode != GradientMode::None || (is_health && cfg.health_gradient);
    Color hi = scale_rgb(base, 1.25f);
    Color lo = scale_rgb(base, 0.62f);
    if (cfg.glow_gradient) lo = mix_color(base, cfg.glow_accent_color, 0.45f);
    if (use_gradient) {
        if (horizontal_fill) {
            dl->AddRectFilledMultiColor(fill_min, fill_max, col_u32(hi), col_u32(hi), col_u32(lo),
                                        col_u32(lo));
        } else {
            dl->AddRectFilledMultiColor(fill_min, fill_max, col_u32(hi), col_u32(lo), col_u32(lo),
                                        col_u32(hi));
        }
    } else {
        dl->AddRectFilled(fill_min, fill_max, col_u32(base));
    }

    if (cfg.scanline_enabled) draw_scanlines_rect(dl, cfg, fill_min, fill_max, fade);

    if (show_number && font != nullptr) {
        const float font_size = std::max(10.0f, cfg.name_font_size * 0.82f);
        const Color tc = apply_alpha(color, opacity * fade);
        if (horizontal_fill) {
            const ImVec2 ts = text_size(font, font_size, number_text);
            float tx = 0.0f;
            if (position == BarPosition::Left) {
                tx = slot_min.x - ts.x - 3.0f;
            } else {
                tx = slot_max.x + 3.0f;
            }
            const float ty = fill_min.y + (fill_max.y - fill_min.y) * 0.5f - ts.y * 0.5f;
            draw_text_styled(dl, font, cfg, number_text, ImVec2{tx, ty}, font_size, tc, 1.0f,
                             fade, glow_boost, time);
        } else {
            const float ty = (position == BarPosition::Top)
                                 ? slot_min.y - text_size(font, font_size, number_text).y - 2.0f
                                 : slot_max.y + 2.0f;
            draw_text_centered(dl, font, cfg, number_text,
                               slot_min.x + (slot_max.x - slot_min.x) * 0.5f, ty, font_size, tc,
                               1.0f, fade, glow_boost, time);
        }
    }
}

void draw_arrow_esp(ImDrawList* dl, ImFont* font, const Config& cfg, float screen_w,
                    float screen_h, const ImVec2& dir, float distance_m, float opacity,
                    float fade, float glow_boost, float time) {
    if (!cfg.arrows_enabled || opacity <= 0.0f || fade <= 0.001f) return;
    const float len = std::sqrt(dir.x * dir.x + dir.y * dir.y);
    if (!std::isfinite(len) || len < 1e-4f) return;
    const ImVec2 d{dir.x / len, dir.y / len};
    const ImVec2 center{screen_w * 0.5f, screen_h * 0.5f};
    const float margin = 34.0f;
    const float half_w = std::max(10.0f, screen_w * 0.5f - margin);
    const float half_h = std::max(10.0f, screen_h * 0.5f - margin);
    float t = FLT_MAX;
    if (std::fabs(d.x) > 1e-5f) t = std::min(t, half_w / std::fabs(d.x));
    if (std::fabs(d.y) > 1e-5f) t = std::min(t, half_h / std::fabs(d.y));
    if (t == FLT_MAX) return;
    const ImVec2 pos{center.x + d.x * t, center.y + d.y * t};
    const float size = std::max(4.0f, cfg.arrows_size);
    const ImVec2 perp{-d.y, d.x};
    const ImVec2 tip{pos.x + d.x * size, pos.y + d.y * size};
    const ImVec2 base_center{pos.x - d.x * size * 0.35f, pos.y - d.y * size * 0.35f};
    const ImVec2 b1{base_center.x + perp.x * size * 0.55f,
                    base_center.y + perp.y * size * 0.55f};
    const ImVec2 b2{base_center.x - perp.x * size * 0.55f,
                    base_center.y - perp.y * size * 0.55f};

    const Color base = apply_alpha(cfg.arrow_color, opacity * fade);
    draw_glow_triangle(dl, cfg, tip, b1, b2, cfg.arrow_color, opacity * fade, glow_boost, time,
                       size);
    if (cfg.chromatic_aberration) {
        Color red{1.0f, 0.0f, 0.0f, clamp01(0.35f * opacity * fade)};
        Color blue{0.0f, 0.35f, 1.0f, clamp01(0.30f * opacity * fade)};
        dl->AddTriangleFilled(ImVec2(tip.x - 1.5f, tip.y), ImVec2(b1.x - 1.5f, b1.y),
                              ImVec2(b2.x - 1.5f, b2.y), col_u32(red));
        dl->AddTriangleFilled(ImVec2(tip.x + 1.5f, tip.y), ImVec2(b1.x + 1.5f, b1.y),
                              ImVec2(b2.x + 1.5f, b2.y), col_u32(blue));
    }
    dl->AddTriangleFilled(tip, b1, b2, col_u32(base));
    Color outline = cfg.outline_color;
    outline.a = clamp01(outline.a * opacity * fade * 0.9f);
    dl->AddTriangle(tip, b1, b2, col_u32(outline), std::max(1.0f, cfg.outline_thickness));

    if (cfg.arrows_show_distance && font != nullptr) {
        char buf[48];
        if (cfg.distance_format == DistanceFormat::Feet) {
            std::snprintf(buf, sizeof(buf), "%.0f ft", static_cast<double>(distance_m * 3.2808399f));
        } else {
            std::snprintf(buf, sizeof(buf), "%.0f m", static_cast<double>(distance_m));
        }
        const std::string label(buf);
        const float font_size = std::max(11.0f, cfg.name_font_size * 0.8f);
        const ImVec2 ts = text_size(font, font_size, label);
        ImVec2 tp{pos.x - d.x * (size + 8.0f) - ts.x * 0.5f,
                  pos.y - d.y * (size + 8.0f) - ts.y * 0.5f};
        tp.x = clampf(tp.x, 2.0f, screen_w - ts.x - 2.0f);
        tp.y = clampf(tp.y, 2.0f, screen_h - ts.y - 2.0f);
        draw_text_styled(dl, font, cfg, label, tp, font_size, cfg.distance_color,
                         cfg.distance_opacity, fade, glow_boost, time);
    }
}

void draw_fov_circle(ImDrawList* dl, const Config& cfg, float screen_w, float screen_h,
                     float time) {
    if (!cfg.fov_circle_enabled || cfg.fov_circle_opacity <= 0.0f) return;
    const ImVec2 center{screen_w * 0.5f, screen_h * 0.5f};
    const float radius = std::max(4.0f, cfg.fov_circle_radius);
    const float opacity = clamp01(cfg.fov_circle_opacity);
    draw_glow_circle(dl, cfg, center, radius, cfg.fov_circle_thickness, cfg.fov_circle_color,
                     opacity, 1.0f, time);
    Color c = apply_alpha(cfg.fov_circle_color, opacity);
    dl->AddCircle(center, radius, col_u32(c), 64, cfg.fov_circle_thickness);
    if (cfg.chromatic_aberration) {
        Color red{1.0f, 0.0f, 0.0f, clamp01(0.3f * opacity)};
        Color blue{0.0f, 0.35f, 1.0f, clamp01(0.25f * opacity)};
        dl->AddCircle(ImVec2(center.x - 1.5f, center.y), radius, col_u32(red), 64,
                      cfg.fov_circle_thickness);
        dl->AddCircle(ImVec2(center.x + 1.5f, center.y), radius, col_u32(blue), 64,
                      cfg.fov_circle_thickness);
    }
}

// __ESP_CPP_IMPL__

} // namespace

// ---------------------------------------------------------------------------
// Esp implementation
// ---------------------------------------------------------------------------
struct Esp::Impl {
    struct EntityState {
        float alpha = 0.0f;
        float health_smooth = 100.0f;
        double damage_until = 0.0;
        float last_health = -1.0f;
        double last_seen = 0.0;
    };

    struct PlayerDraw {
        std::uintptr_t pawn = 0;
        int index = 0;
        bool teammate = false;
        int health = 0;
        int armor = 0;
        float distance = 0.0f;
        std::string name;
        std::string weapon;
        bool visible = true;
        bool spotted = false;
        bool spotted_ok = false;
        bool on_screen = false;
        bool have_box = false;
        BoxRect box;
        ImVec2 feet_screen{0.0f, 0.0f};
        ImVec2 head_screen{0.0f, 0.0f};
        bool have_head = false;
        std::array<ImVec2, kMaxBones> bone_screen{};
        std::array<bool, kMaxBones> bone_valid{};
        Vec3 origin;
        Vec3 eye_angles;
        bool have_eye_angles = false;
    };

    Config cfg;
    std::string config_path = "esp_config.json";
    ReadMemoryFn reader;
    ImFont* mono_font = nullptr;
    std::uintptr_t client_base = 0;
    bool initialized = false;
    double last_clock = 0.0;
    float anim_time = 0.0f;
    std::unordered_map<std::uintptr_t, EntityState> states;

    bool read_bytes(std::uintptr_t address, void* out, std::size_t size) const {
        if (address == 0 || out == nullptr || size == 0) return false;
        if (reader) {
            try {
                return reader(address, out, size);
            } catch (...) {
                return false;
            }
        }
        return default_read_memory(address, out, size);
    }

    template <typename T>
    bool read(std::uintptr_t address, T& out) const {
        return read_bytes(address, &out, sizeof(T));
    }

    bool read_ptr(std::uintptr_t address, std::uintptr_t& out) const {
        return read(address, out) && valid_ptr(out);
    }

    bool read_vec3(std::uintptr_t address, Vec3& out) const {
        float v[3] = {};
        if (!read_bytes(address, v, sizeof(v))) return false;
        out = Vec3{v[0], v[1], v[2]};
        return valid_vec(out);
    }

    bool read_entity(std::uintptr_t list, int index, std::uintptr_t& out) const {
        if (!valid_ptr(list) || index <= 0 || index > 0x7FFF) return false;
        const std::uintptr_t chunk_slot =
            list + 0x10u + 0x8u * static_cast<std::uintptr_t>((index & 0x7FFF) >> 9);
        std::uintptr_t chunk = 0;
        if (!read_ptr(chunk_slot, chunk)) return false;
        const std::uintptr_t entry_slot =
            chunk + 0x8u * static_cast<std::uintptr_t>(index & 0x1FF);
        return read_ptr(entry_slot, out);
    }

    bool read_name(std::uintptr_t controller, std::string& out) const {
        if (!valid_ptr(controller) || cfg.offsets.m_iszPlayerName == 0) return false;
        char raw[128] = {};
        if (!read_bytes(controller + cfg.offsets.m_iszPlayerName, raw, sizeof(raw))) {
            return false;
        }
        out = sanitize_text(raw, sizeof(raw));
        return !out.empty();
    }

    std::string read_weapon(std::uintptr_t pawn, std::uintptr_t list) const {
        if (!valid_ptr(pawn) || !valid_ptr(list)) return std::string();
        std::uintptr_t services = 0;
        if (!read_ptr(pawn + cfg.offsets.m_pWeaponServices, services)) return std::string();
        std::uint32_t active_handle = 0;
        if (!read(services + cfg.offsets.m_hActiveWeapon, active_handle)) return std::string();
        const int weapon_index = static_cast<int>(active_handle & 0x7FFFu);
        if (weapon_index == 0) return std::string();
        std::uintptr_t weapon_entity = 0;
        if (!read_entity(list, weapon_index, weapon_entity)) return std::string();
        std::uint16_t def_index = 0;
        if (!read(weapon_entity + cfg.offsets.m_iItemDefinitionIndex, def_index)) {
            return std::string();
        }
        return format_weapon(static_cast<int>(def_index), cfg);
    }

    bool read_origin(std::uintptr_t pawn, Vec3& origin, std::uintptr_t& scene) const {
        if (!read_ptr(pawn + cfg.offsets.m_pGameSceneNode, scene)) return false;
        return read_vec3(scene + cfg.offsets.m_vecAbsOrigin, origin);
    }

    bool read_bone_world(std::uintptr_t bones_ptr, int index, Vec3& out) const {
        if (!valid_ptr(bones_ptr) || index < 0 || index >= kMaxBones) return false;
        const std::uintptr_t address =
            bones_ptr + static_cast<std::uintptr_t>(index) * cfg.offsets.bone_stride;
        return read_vec3(address, out);
    }

    bool read_eye_angles(std::uintptr_t pawn, Vec3& out) const {
        if (cfg.offsets.m_angEyeAngles == 0) return false;
        float angles[3] = {};
        if (!read_bytes(pawn + cfg.offsets.m_angEyeAngles, angles, sizeof(angles))) return false;
        if (!std::isfinite(angles[0]) || !std::isfinite(angles[1]) ||
            !std::isfinite(angles[2])) {
            return false;
        }
        out = Vec3{angles[0], angles[1], angles[2]};
        return true;
    }

    Vec3 read_view_offset(std::uintptr_t pawn) const {
        Vec3 offset;
        if (cfg.offsets.m_vecViewOffset != 0 &&
            read_vec3(pawn + cfg.offsets.m_vecViewOffset, offset)) {
            return offset;
        }
        return Vec3{0.0f, 0.0f, 64.0f};
    }

    void update_state(EntityState& st, const PlayerDraw& p, bool draw_arrow, double wall,
                      float dt) const {
        st.last_seen = wall;
        if (st.last_health < 0.0f) st.last_health = static_cast<float>(p.health);
        if (cfg.pulse_on_damage && static_cast<float>(p.health) < st.last_health) {
            st.damage_until = wall + std::max(0.05, static_cast<double>(cfg.pulse_duration));
        }
        st.last_health = static_cast<float>(p.health);

        float target = 1.0f;
        if (cfg.visible_check && !p.visible && !draw_arrow) {
            target = clamp01(cfg.invisible_opacity_scale);
        }
        const float step =
            cfg.fade_speed <= 0.001f ? 1.0f : clamp01(dt / std::max(0.01f, cfg.fade_speed));
        if (st.alpha < target) {
            st.alpha = std::min(target, st.alpha + step);
        } else if (st.alpha > target) {
            st.alpha = std::max(target, st.alpha - step);
        }
        const float smooth_t = clamp01(dt * 8.0f * std::max(0.1f, cfg.animation_speed));
        st.health_smooth += (static_cast<float>(p.health) - st.health_smooth) * smooth_t;
    }

    void draw_player(ImDrawList* dl, ImFont* font, const PlayerDraw& p, const EntityState& st,
                     double wall) const {
        const float time = anim_time;
        const float fade = clamp01(st.alpha);
        if (fade <= 0.001f) return;

        float damage_t = 0.0f;
        if (cfg.pulse_on_damage && wall < st.damage_until && cfg.pulse_duration > 0.0f) {
            damage_t = static_cast<float>((st.damage_until - wall) / cfg.pulse_duration);
        }
        float glow_boost = 1.0f + clamp01(damage_t) * 1.7f;
        const bool low_health = p.health > 0 && p.health <= 30;
        if (low_health) glow_boost *= 1.25f;

        const Color box_color = resolve_target_color(cfg.box_color, p.teammate, p.visible, cfg);
        const Color skeleton_color =
            resolve_target_color(cfg.skeleton_color, p.teammate, p.visible, cfg);
        const Color name_color = resolve_target_color(cfg.name_color, p.teammate, p.visible, cfg);
        const Color weapon_color =
            resolve_target_color(cfg.weapon_color, p.teammate, p.visible, cfg);
        const Color distance_color = resolve_target_color(cfg.distance_color, p.teammate, p.visible, cfg);
        const Color head_color =
            resolve_target_color(cfg.head_circle_color, p.teammate, p.visible, cfg);
        const Color snapline_color =
            resolve_target_color(cfg.snapline_color, p.teammate, p.visible, cfg);

        const bool arrow_only = !p.on_screen || !p.have_box;
        if (arrow_only) {
            if (cfg.arrows_enabled && !p.teammate) {
                ImVec2 dir;
                if (offscreen_direction(projection_matrix_cached, p.origin, dir)) {
                    draw_arrow_esp(dl, font, cfg, cache_screen_w, cache_screen_h, dir, p.distance,
                                   cfg.arrows_opacity, fade, glow_boost, time);
                }
            }
            return;
        }

        const ImVec2 target_point{p.box.x + p.box.w * 0.5f, p.box.y + p.box.h};
        if (cfg.snapline_enabled) {
            draw_snapline(dl, font, cfg, p.box, target_point, snapline_color, cfg.snapline_opacity,
                          fade, glow_boost, time);
        }

        // Skeleton.
        if (cfg.skeleton_enabled) {
            const Color sk = apply_alpha(skeleton_color, clamp01(cfg.skeleton_opacity * fade));
            if (sk.a > 0.001f) {
                for (const BoneLink& link : kSkeletonLinks) {
                    if (link.a < 0 || link.a >= kMaxBones || link.b < 0 || link.b >= kMaxBones) {
                        continue;
                    }
                    if (!p.bone_valid[link.a] || !p.bone_valid[link.b]) continue;
                    const ImVec2 a = p.bone_screen[link.a];
                    const ImVec2 b = p.bone_screen[link.b];
                    Color line_color = skeleton_color;
                    if (cfg.gradient_mode != GradientMode::None) {
                        const float mid_y = (a.y + b.y) * 0.5f;
                        const float tgrad = clamp01((mid_y - p.box.y) / std::max(1.0f, p.box.h));
                        const Color grad_end =
                            cfg.glow_gradient
                                ? cfg.glow_accent_color
                                : scale_rgb(skeleton_color, 0.55f);
                        line_color = mix_color(skeleton_color, grad_end,
                                               cfg.gradient_mode == GradientMode::Vertical
                                                   ? tgrad
                                                   : clamp01((a.x + b.x) * 0.5f / std::max(1.0f, cache_screen_w)));
                    }
                    draw_glow_line(dl, cfg, a, b, cfg.skeleton_thickness, line_color,
                                   cfg.skeleton_opacity * fade, glow_boost, time);
                    if (cfg.chromatic_aberration) {
                        Color red{1.0f, 0.0f, 0.0f, clamp01(0.32f * fade)};
                        Color blue{0.0f, 0.35f, 1.0f, clamp01(0.28f * fade)};
                        dl->AddLine(ImVec2(a.x - 1.5f, a.y), ImVec2(b.x - 1.5f, b.y),
                                    col_u32(red), cfg.skeleton_thickness);
                        dl->AddLine(ImVec2(a.x + 1.5f, a.y), ImVec2(b.x + 1.5f, b.y),
                                    col_u32(blue), cfg.skeleton_thickness);
                    }
                    Color sk_line = apply_alpha(line_color, clamp01(cfg.skeleton_opacity * fade));
                    dl->AddLine(a, b, col_u32(sk_line), cfg.skeleton_thickness);
                    if (cfg.skeleton_joints && (link.a == 1 || link.a == 5 || link.a == 6)) {
                        dl->AddCircleFilled(a, std::max(1.5f, cfg.skeleton_thickness * 1.3f),
                                            col_u32(sk));
                    }
                }
                if (cfg.skeleton_joints) {
                    for (int i = 0; i < kMaxBones; ++i) {
                        if (!p.bone_valid[i]) continue;
                        if (i == 0 || i == 7 || i == 11 || i == 15 || i == 16 || i > 22) continue;
                        dl->AddCircleFilled(p.bone_screen[i],
                                            std::max(1.4f, cfg.skeleton_thickness * 1.2f),
                                            col_u32(sk));
                    }
                }
            }
        }

        draw_box_esp(dl, cfg, p.box, box_color, cfg.box_opacity, fade, glow_boost, time);

        const float pct_smooth = clamp01(st.health_smooth / 100.0f);
        const Color hp_color =
            health_color_for(pct_smooth, cfg);
        if (cfg.health_enabled) {
            draw_bar_esp(dl, font, cfg, p.box, cfg.health_position, cfg.health_width, 0.0f,
                         pct_smooth, hp_color, cfg.health_opacity, fade, cfg.health_show_number,
                         std::to_string(p.health), true, glow_boost, time);
        }
        if (cfg.armor_enabled && p.armor > 0) {
            const float armor_extra = cfg.health_enabled ? cfg.health_width + 2.0f : 0.0f;
            draw_bar_esp(dl, font, cfg, p.box, cfg.health_position, cfg.armor_width, armor_extra,
                         clamp01(p.armor / 100.0f), cfg.armor_color, cfg.armor_opacity, fade,
                         cfg.armor_show_number, std::to_string(p.armor), false, glow_boost, time);
        }

        if (cfg.head_circle_enabled && p.have_head) {
            draw_glow_circle(dl, cfg, p.head_screen, cfg.head_circle_radius,
                             cfg.head_circle_thickness, head_color,
                             cfg.head_circle_opacity * fade, glow_boost, time);
            if (cfg.chromatic_aberration) {
                Color red{1.0f, 0.0f, 0.0f, clamp01(0.32f * fade)};
                Color blue{0.0f, 0.35f, 1.0f, clamp01(0.28f * fade)};
                dl->AddCircle(ImVec2(p.head_screen.x - 1.5f, p.head_screen.y),
                              cfg.head_circle_radius, col_u32(red), 32, cfg.head_circle_thickness);
                dl->AddCircle(ImVec2(p.head_screen.x + 1.5f, p.head_screen.y),
                              cfg.head_circle_radius, col_u32(blue), 32, cfg.head_circle_thickness);
            }
            Color hc = apply_alpha(head_color, cfg.head_circle_opacity * fade);
            dl->AddCircle(p.head_screen, cfg.head_circle_radius, col_u32(hc), 32,
                          cfg.head_circle_thickness);
        }

        const float center_x = p.box.x + p.box.w * 0.5f;
        const float name_size = std::max(8.0f, cfg.name_font_size);
        const float small_size = std::max(9.0f, cfg.name_font_size * 0.82f);
        if (cfg.name_enabled) {
            const std::string name = p.name.empty() ? std::string("player") : p.name;
            const ImVec2 ts = text_size(font, name_size, name);
            draw_text_centered(dl, font, cfg, name, center_x, p.box.y - ts.y - 4.0f, name_size,
                               name_color, cfg.name_opacity, fade, glow_boost, time);
            if (cfg.scanline_enabled) {
                draw_scanlines_rect(dl, cfg,
                                    ImVec2(center_x - ts.x * 0.5f, p.box.y - ts.y - 4.0f),
                                    ImVec2(center_x + ts.x * 0.5f, p.box.y - 4.0f), fade);
            }
        }

        float below_y = p.box.y + p.box.h + 3.0f;
        if (cfg.weapon_enabled && !p.weapon.empty()) {
            const ImVec2 ws = text_size(font, small_size, p.weapon);
            draw_text_centered(dl, font, cfg, p.weapon, center_x, below_y, small_size,
                               weapon_color, cfg.weapon_opacity, fade, glow_boost, time);
            below_y += ws.y + 2.0f;
        }
        if (cfg.distance_enabled) {
            char buf[48];
            if (cfg.distance_format == DistanceFormat::Feet) {
                std::snprintf(buf, sizeof(buf), "%.0f ft",
                              static_cast<double>(p.distance * 3.2808399f));
            } else {
                std::snprintf(buf, sizeof(buf), "%.0f m", static_cast<double>(p.distance));
            }
            draw_text_centered(dl, font, cfg, std::string(buf), center_x, below_y, small_size,
                               distance_color, cfg.distance_opacity, fade, glow_boost, time);
        }

        if (cfg.view_direction_enabled && p.have_eye_angles) {
            const float pitch = p.eye_angles.x * (kPi / 180.0f);
            const float yaw = p.eye_angles.y * (kPi / 180.0f);
            const float cp = std::cos(pitch);
            const Vec3 forward{cp * std::cos(yaw), cp * std::sin(yaw), -std::sin(pitch)};
            const Vec3 eye = p.origin + read_view_offset(p.pawn);
            const Vec3 end = eye + forward * cfg.view_direction_length;
            ImVec2 eye_screen;
            ImVec2 end_screen;
            if (world_to_screen(projection_matrix_cached, eye, cache_screen_w, cache_screen_h,
                                eye_screen) &&
                world_to_screen(projection_matrix_cached, end, cache_screen_w, cache_screen_h,
                                end_screen)) {
                const Color vc = cfg.view_direction_color;
                draw_glow_line(dl, cfg, eye_screen, end_screen, 1.5f, vc,
                               cfg.view_direction_opacity * fade, glow_boost, time);
                Color c = apply_alpha(vc, cfg.view_direction_opacity * fade);
                dl->AddLine(eye_screen, end_screen, col_u32(c), 1.5f);
            }
        }

        if (cfg.scanline_enabled && cfg.box_enabled) {
            // Box scanlines are already drawn inside draw_box_esp.
        }
    }

    // Per-frame cached screen/matrix used by helper drawing functions.
    mutable float projection_matrix_cached[16] = {};
    mutable float cache_screen_w = 0.0f;
    mutable float cache_screen_h = 0.0f;

    void render_impl(float screen_w, float screen_h, float delta_time) {
        if (!cfg.enabled) return;
        if (cfg.stream_proof && is_streaming_active()) return;
        if (client_base == 0) return;
        if (ImGui::GetCurrentContext() == nullptr) return;
        const ImGuiIO& io = ImGui::GetIO();
        if (screen_w <= 0.0f) screen_w = io.DisplaySize.x;
        if (screen_h <= 0.0f) screen_h = io.DisplaySize.y;
        if (screen_w <= 1.0f || screen_h <= 1.0f) return;
        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        if (dl == nullptr) return;
        ImFont* font = mono_font != nullptr ? mono_font : ImGui::GetFont();
        if (font == nullptr) return;

        const double wall = now_seconds();
        float dt = 0.0f;
        if (delta_time > 0.0f) {
            dt = std::min(delta_time, 0.25f);
            last_clock = wall;
        } else {
            dt = last_clock > 0.0 ? static_cast<float>(std::min(0.25, wall - last_clock)) : 0.016f;
            last_clock = wall;
        }
        anim_time += dt;

        float matrix[16] = {};
        if (!read_bytes(client_base + cfg.offsets.dwViewMatrix, matrix, sizeof(matrix))) {
            return;
        }
        std::memcpy(projection_matrix_cached, matrix, sizeof(matrix));
        cache_screen_w = screen_w;
        cache_screen_h = screen_h;

        std::uintptr_t local_pawn = 0;
        const bool have_local =
            read_ptr(client_base + cfg.offsets.dwLocalPlayerPawn, local_pawn);
        int local_team = 0;
        Vec3 local_origin{};
        bool have_local_origin = false;
        Vec3 local_camera{};
        if (have_local) {
            std::uint8_t team = 0;
            if (read(local_pawn + cfg.offsets.m_iTeamNum, team)) local_team = team;
            std::uintptr_t local_scene = 0;
            have_local_origin = read_origin(local_pawn, local_origin, local_scene);
            if (have_local_origin) {
                local_camera = local_origin + read_view_offset(local_pawn);
            }
        }
        (void)local_camera;

        std::uintptr_t list = 0;
        if (!read_ptr(client_base + cfg.offsets.dwEntityList, list)) return;

        if (cfg.fov_circle_enabled) draw_fov_circle(dl, cfg, screen_w, screen_h, anim_time);

        std::unordered_set<std::uintptr_t> seen;
        seen.reserve(96);
        for (int index = 1; index <= 64; ++index) {
            std::uintptr_t controller_entity = 0;
            if (!read_entity(list, index, controller_entity)) continue;

            std::uintptr_t pawn = 0;
            std::uintptr_t controller = controller_entity;
            bool got_pawn = false;
            if (cfg.offsets.m_hPlayerPawn != 0) {
                std::uint32_t handle = 0;
                if (read(controller_entity + cfg.offsets.m_hPlayerPawn, handle) &&
                    (handle & 0x7FFFu) != 0 && (handle & 0x7FFFu) != 0x7FFFu) {
                    const int pawn_index = static_cast<int>(handle & 0x7FFFu);
                    if (read_entity(list, pawn_index, pawn)) got_pawn = true;
                }
            }
            if (!got_pawn) {
                // Fallback for builds where the list directly holds pawns.
                pawn = controller_entity;
                controller = 0;
            }
            if (!valid_ptr(pawn) || pawn == local_pawn) continue;
            if (!seen.insert(pawn).second) continue;

            PlayerDraw player;
            player.pawn = pawn;
            player.index = index;
            std::uintptr_t scene = 0;
            if (!read_origin(pawn, player.origin, scene)) continue;

            if (cfg.offsets.m_bDormant != 0) {
                std::uint8_t dormant = 0;
                if (read(scene + cfg.offsets.m_bDormant, dormant) && cfg.dormant_check &&
                    dormant != 0) {
                    continue;
                }
            }
            if (cfg.ignore_dead && cfg.offsets.m_lifeState != 0) {
                std::uint8_t life = 0;
                if (read(pawn + cfg.offsets.m_lifeState, life) && life != 0) continue;
            }

            int health = 0;
            if (!read(pawn + cfg.offsets.m_iHealth, health) || health <= 0 || health > 1000) {
                continue;
            }
            player.health = health;

            std::uint8_t team_byte = 0;
            read(pawn + cfg.offsets.m_iTeamNum, team_byte);
            const int team = static_cast<int>(team_byte);
            player.teammate = team != 0 && local_team != 0 && team == local_team;
            if (cfg.team_check && player.teammate) continue;

            int armor = 0;
            if (read(pawn + cfg.offsets.m_ArmorValue, armor)) {
                player.armor = std::clamp(armor, 0, 100);
            }

            if (have_local_origin) {
                const Vec3 delta = player.origin - local_origin;
                player.distance = vec_length(delta) * 0.0254f;
            }
            if (cfg.max_distance > 0.0f && player.distance > cfg.max_distance) continue;

            if (controller != 0) {
                if (!read_name(controller, player.name)) player.name.clear();
            }
            if (cfg.weapon_enabled) {
                player.weapon = read_weapon(pawn, list);
            }

            if (cfg.offsets.m_entitySpottedState != 0 && cfg.offsets.m_bSpotted != 0) {
                std::uint8_t spotted = 0;
                if (read(pawn + cfg.offsets.m_entitySpottedState + cfg.offsets.m_bSpotted,
                         spotted)) {
                    player.spotted = spotted != 0;
                    player.spotted_ok = true;
                }
            }

            player.have_eye_angles = read_eye_angles(pawn, player.eye_angles);

            std::uintptr_t bone_array = 0;
            bool have_bones = false;
            if (cfg.offsets.m_boneArray != 0) {
                std::uintptr_t model_state = scene + cfg.offsets.m_modelState;
                have_bones = read_ptr(model_state + cfg.offsets.m_boneArray, bone_array);
            }
            Vec3 head_world = player.origin + Vec3{0.0f, 0.0f, 72.0f};
            if (have_bones) {
                Vec3 head_bone_pos;
                if (read_bone_world(bone_array, cfg.offsets.head_bone, head_bone_pos)) {
                    head_world = head_bone_pos;
                }
            }
            player.have_head =
                world_to_screen(matrix, head_world, screen_w, screen_h, player.head_screen);
            const bool have_feet =
                world_to_screen(matrix, player.origin, screen_w, screen_h, player.feet_screen);
            if (player.have_head && have_feet) {
                const float top = std::min(player.feet_screen.y, player.head_screen.y);
                const float bottom = std::max(player.feet_screen.y, player.head_screen.y);
                const float height = bottom - top;
                if (height >= 4.0f && height <= screen_h * 2.0f) {
                    const float width =
                        std::max(6.0f, height * std::max(0.1f, cfg.box_width_scale));
                    const float cx = (player.feet_screen.x + player.head_screen.x) * 0.5f;
                    player.box = BoxRect{cx - width * 0.5f, top, width, height};
                    player.have_box = true;
                }
            }

            if (cfg.skeleton_enabled && have_bones) {
                for (int bone = 0; bone < kMaxBones; ++bone) {
                    Vec3 bw;
                    if (!read_bone_world(bone_array, bone, bw)) continue;
                    ImVec2 bs;
                    if (!world_to_screen(matrix, bw, screen_w, screen_h, bs)) continue;
                    player.bone_screen[static_cast<std::size_t>(bone)] = bs;
                    player.bone_valid[static_cast<std::size_t>(bone)] = true;
                }
            }

            player.on_screen =
                player.have_box && player.box.x < screen_w && player.box.x + player.box.w > 0.0f &&
                player.box.y < screen_h && player.box.y + player.box.h > 0.0f;
            player.visible = cfg.visible_check
                                 ? (player.spotted_ok ? player.spotted : player.on_screen)
                                 : true;
            const bool arrow = (!player.on_screen || !player.have_box) && cfg.arrows_enabled &&
                               !player.teammate;
            EntityState& st = states[pawn];
            update_state(st, player, arrow, wall, dt);
            draw_player(dl, font, player, st, wall);
        }

        // Drop stale animation states.
        for (auto it = states.begin(); it != states.end();) {
            if (wall - it->second.last_seen > 5.0) {
                it = states.erase(it);
            } else {
                ++it;
            }
        }
    }
};

// ---------------------------------------------------------------------------
// Config I/O
// ---------------------------------------------------------------------------
bool load_config_file(const std::string& path, Config& cfg) {
    if (path.empty()) return false;
    try {
        std::ifstream file(path);
        if (!file.is_open()) return false;
        nlohmann::json j = nlohmann::json::parse(file, nullptr, false);
        if (j.is_discarded() || !j.is_object()) return false;
        config_from_json(j, cfg);
        return true;
    } catch (...) {
        return false;
    }
}

bool save_config_file(const std::string& path, const Config& cfg) {
    if (path.empty()) return false;
    try {
        const std::filesystem::path p(path);
        if (p.has_parent_path()) {
            std::error_code ec;
            std::filesystem::create_directories(p.parent_path(), ec);
        }
        const nlohmann::json j = config_to_json(cfg);
        const std::string tmp = path + ".tmp";
        {
            std::ofstream file(tmp, std::ios::binary | std::ios::trunc);
            if (!file.is_open()) return false;
            const std::string data = j.dump(2);
            file.write(data.data(), static_cast<std::streamsize>(data.size()));
            if (!file.good()) return false;
        }
        std::error_code ec;
        std::filesystem::remove(p, ec);
        ec.clear();
        std::filesystem::rename(tmp, p, ec);
        if (ec) {
            std::error_code ignored;
            std::filesystem::remove(tmp, ignored);
            return false;
        }
        return true;
    } catch (...) {
        return false;
    }
}

// ---------------------------------------------------------------------------
// ImGui VISUAL settings section
// ---------------------------------------------------------------------------
void color_row(const char* label, Color& color) {
    float v[4] = {color.r, color.g, color.b, color.a};
    if (ImGui::ColorEdit4(label, v,
                          ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_AlphaPreviewHalf |
                              ImGuiColorEditFlags_Float)) {
        color = Color{clamp01(v[0]), clamp01(v[1]), clamp01(v[2]), clamp01(v[3])};
    }
}

const char* const kBoxStyleNames[] = {"Full", "Corner", "Dashed", "Gradient"};
const char* const kBarPosNames[] = {"Left", "Right", "Top", "Bottom"};
const char* const kHealthModeNames[] = {"Dynamic", "Static"};
const char* const kWeaponModeNames[] = {"Text", "Icon"};
const char* const kDistanceFormatNames[] = {"Meters (m)", "Feet (ft)"};
const char* const kSnaplineNames[] = {"Bottom", "Center"};
const char* const kGradientNames[] = {"None", "Vertical", "Horizontal"};

void draw_settings_section(Config& cfg, const std::string& config_path, Esp& esp) {
    if (!ImGui::CollapsingHeader("VISUAL", ImGuiTreeNodeFlags_DefaultOpen)) return;

    ImGui::Checkbox("ESP Enabled", &cfg.enabled);
    ImGui::Checkbox("Team check", &cfg.team_check);
    ImGui::Checkbox("Visible check", &cfg.visible_check);
    ImGui::Checkbox("Dormant check (ignore dormant)", &cfg.dormant_check);
    ImGui::Checkbox("Ignore dead", &cfg.ignore_dead);
    ImGui::SliderFloat("Max distance (m)", &cfg.max_distance, 10.0f, 1000.0f, "%.0f");
    ImGui::Checkbox("Stream mode (hide when OBS is active)", &cfg.stream_proof);

    if (ImGui::TreeNode("Target colors")) {
        color_row("Enemy color", cfg.enemy_color);
        color_row("Teammate color", cfg.teammate_color);
        color_row("Visible color", cfg.visible_color);
        color_row("Invisible color", cfg.invisible_color);
        ImGui::Checkbox("Use team colors instead of element colors", &cfg.color_mode_team);
        ImGui::SliderFloat("Invisible opacity scale", &cfg.invisible_opacity_scale, 0.0f, 1.0f,
                           "%.2f");
        ImGui::TreePop();
    }

    if (ImGui::TreeNode("Box")) {
        ImGui::Checkbox("Box enabled", &cfg.box_enabled);
        int style = static_cast<int>(cfg.box_style);
        if (ImGui::Combo("Style", &style, kBoxStyleNames, IM_ARRAYSIZE(kBoxStyleNames))) {
            cfg.box_style = static_cast<BoxStyle>(std::clamp(style, 0, 3));
        }
        ImGui::SliderFloat("Thickness", &cfg.box_thickness, 0.5f, 8.0f, "%.1f px");
        ImGui::SliderFloat("Corner radius", &cfg.box_radius, 0.0f, 24.0f, "%.1f px");
        ImGui::SliderFloat("Width scale", &cfg.box_width_scale, 0.2f, 1.0f, "%.2f");
        color_row("Box color", cfg.box_color);
        ImGui::SliderFloat("Box opacity", &cfg.box_opacity, 0.0f, 1.0f, "%.2f");
        ImGui::SliderFloat("Box fill opacity", &cfg.box_fill_opacity, 0.0f, 1.0f, "%.2f");
        ImGui::Checkbox("Box outline", &cfg.box_outline);
        ImGui::SliderFloat("Corner length", &cfg.box_corner_length, 0.05f, 0.5f, "%.2f");
        ImGui::SliderFloat("Dash length", &cfg.box_dash_length, 2.0f, 30.0f, "%.1f");
        ImGui::SliderFloat("Dash gap", &cfg.box_dash_gap, 1.0f, 20.0f, "%.1f");
        ImGui::TreePop();
    }

    if (ImGui::TreeNode("Health bar")) {
        ImGui::Checkbox("Health enabled", &cfg.health_enabled);
        int pos = static_cast<int>(cfg.health_position);
        if (ImGui::Combo("Position", &pos, kBarPosNames, IM_ARRAYSIZE(kBarPosNames))) {
            cfg.health_position = static_cast<BarPosition>(std::clamp(pos, 0, 3));
        }
        ImGui::SliderFloat("Health width", &cfg.health_width, 1.0f, 20.0f, "%.1f px");
        ImGui::Checkbox("Show health number", &cfg.health_show_number);
        int mode = static_cast<int>(cfg.health_color_mode);
        if (ImGui::Combo("Color mode", &mode, kHealthModeNames, IM_ARRAYSIZE(kHealthModeNames))) {
            cfg.health_color_mode = static_cast<HealthColorMode>(std::clamp(mode, 0, 1));
        }
        ImGui::Checkbox("Health gradient", &cfg.health_gradient);
        color_row("Health color (static)", cfg.health_color);
        ImGui::SliderFloat("Health opacity", &cfg.health_opacity, 0.0f, 1.0f, "%.2f");
        ImGui::TreePop();
    }

    if (ImGui::TreeNode("Armor bar")) {
        ImGui::Checkbox("Armor enabled", &cfg.armor_enabled);
        ImGui::SliderFloat("Armor width", &cfg.armor_width, 1.0f, 20.0f, "%.1f px");
        ImGui::Checkbox("Show armor number", &cfg.armor_show_number);
        color_row("Armor color", cfg.armor_color);
        ImGui::SliderFloat("Armor opacity", &cfg.armor_opacity, 0.0f, 1.0f, "%.2f");
        ImGui::TreePop();
    }

    if (ImGui::TreeNode("Name / text")) {
        ImGui::Checkbox("Name enabled", &cfg.name_enabled);
        ImGui::SliderFloat("Name font size", &cfg.name_font_size, 8.0f, 36.0f, "%.1f px");
        color_row("Name color", cfg.name_color);
        ImGui::SliderFloat("Name opacity", &cfg.name_opacity, 0.0f, 1.0f, "%.2f");
        ImGui::Checkbox("Text shadow", &cfg.text_shadow_enabled);
        ImGui::SliderFloat("Shadow offset", &cfg.shadow_offset, 0.0f, 8.0f, "%.1f px");
        color_row("Shadow color", cfg.shadow_color);
        ImGui::SliderFloat("Shadow opacity", &cfg.shadow_opacity, 0.0f, 1.0f, "%.2f");
        ImGui::Checkbox("Text outline", &cfg.text_outline);
        ImGui::SliderFloat("Text outline thickness", &cfg.text_outline_thickness, 0.0f, 4.0f,
                           "%.1f px");
        ImGui::TreePop();
    }

    if (ImGui::TreeNode("Weapon / distance")) {
        ImGui::Checkbox("Weapon enabled", &cfg.weapon_enabled);
        int wmode = static_cast<int>(cfg.weapon_mode);
        if (ImGui::Combo("Weapon mode", &wmode, kWeaponModeNames,
                         IM_ARRAYSIZE(kWeaponModeNames))) {
            cfg.weapon_mode = static_cast<WeaponMode>(std::clamp(wmode, 0, 1));
        }
        color_row("Weapon color", cfg.weapon_color);
        ImGui::SliderFloat("Weapon opacity", &cfg.weapon_opacity, 0.0f, 1.0f, "%.2f");
        ImGui::Separator();
        ImGui::Checkbox("Distance enabled", &cfg.distance_enabled);
        int dfmt = static_cast<int>(cfg.distance_format);
        if (ImGui::Combo("Distance format", &dfmt, kDistanceFormatNames,
                         IM_ARRAYSIZE(kDistanceFormatNames))) {
            cfg.distance_format = static_cast<DistanceFormat>(std::clamp(dfmt, 0, 1));
        }
        color_row("Distance color", cfg.distance_color);
        ImGui::SliderFloat("Distance opacity", &cfg.distance_opacity, 0.0f, 1.0f, "%.2f");
        ImGui::TreePop();
    }

    if (ImGui::TreeNode("Skeleton")) {
        ImGui::Checkbox("Skeleton enabled", &cfg.skeleton_enabled);
        ImGui::SliderFloat("Skeleton thickness", &cfg.skeleton_thickness, 0.5f, 6.0f,
                           "%.1f px");
        color_row("Skeleton color", cfg.skeleton_color);
        ImGui::SliderFloat("Skeleton opacity", &cfg.skeleton_opacity, 0.0f, 1.0f, "%.2f");
        ImGui::Checkbox("Joint dots", &cfg.skeleton_joints);
        ImGui::TreePop();
    }

    if (ImGui::TreeNode("Head circle")) {
        ImGui::Checkbox("Head circle enabled", &cfg.head_circle_enabled);
        ImGui::SliderFloat("Head radius", &cfg.head_circle_radius, 2.0f, 40.0f, "%.1f px");
        ImGui::SliderFloat("Head thickness", &cfg.head_circle_thickness, 0.5f, 8.0f,
                           "%.1f px");
        color_row("Head circle color", cfg.head_circle_color);
        ImGui::SliderFloat("Head circle opacity", &cfg.head_circle_opacity, 0.0f, 1.0f,
                           "%.2f");
        ImGui::TreePop();
    }

    if (ImGui::TreeNode("Snapline")) {
        ImGui::Checkbox("Snapline enabled", &cfg.snapline_enabled);
        int origin = static_cast<int>(cfg.snapline_origin);
        if (ImGui::Combo("Snapline origin", &origin, kSnaplineNames,
                         IM_ARRAYSIZE(kSnaplineNames))) {
            cfg.snapline_origin = static_cast<SnaplineOrigin>(std::clamp(origin, 0, 1));
        }
        ImGui::SliderFloat("Snapline thickness", &cfg.snapline_thickness, 0.5f, 6.0f,
                           "%.1f px");
        color_row("Snapline color", cfg.snapline_color);
        ImGui::SliderFloat("Snapline opacity", &cfg.snapline_opacity, 0.0f, 1.0f, "%.2f");
        ImGui::TreePop();
    }

    if (ImGui::TreeNode("Off-screen arrows")) {
        ImGui::Checkbox("Arrows enabled", &cfg.arrows_enabled);
        ImGui::SliderFloat("Arrow size", &cfg.arrows_size, 4.0f, 40.0f, "%.1f px");
        ImGui::Checkbox("Show arrow distance", &cfg.arrows_show_distance);
        color_row("Arrow color", cfg.arrow_color);
        ImGui::SliderFloat("Arrows opacity", &cfg.arrows_opacity, 0.0f, 1.0f, "%.2f");
        ImGui::TreePop();
    }

    if (ImGui::TreeNode("View direction")) {
        ImGui::Checkbox("View direction enabled", &cfg.view_direction_enabled);
        ImGui::SliderFloat("View direction length", &cfg.view_direction_length, 5.0f, 500.0f,
                           "%.0f");
        color_row("View direction color", cfg.view_direction_color);
        ImGui::SliderFloat("View direction opacity", &cfg.view_direction_opacity, 0.0f, 1.0f,
                           "%.2f");
        ImGui::TreePop();
    }

    if (ImGui::TreeNode("FOV circle")) {
        ImGui::Checkbox("FOV circle enabled", &cfg.fov_circle_enabled);
        ImGui::SliderFloat("FOV radius", &cfg.fov_circle_radius, 10.0f, 2000.0f, "%.0f px");
        ImGui::SliderFloat("FOV thickness", &cfg.fov_circle_thickness, 0.5f, 8.0f, "%.1f px");
        color_row("FOV color", cfg.fov_circle_color);
        ImGui::SliderFloat("FOV opacity", &cfg.fov_circle_opacity, 0.0f, 1.0f, "%.2f");
        ImGui::TreePop();
    }

    if (ImGui::TreeNode("Glow / neon")) {
        ImGui::Checkbox("Glow enabled", &cfg.glow_enabled);
        ImGui::SliderFloat("Glow intensity", &cfg.glow_intensity, 0.0f, 100.0f, "%.0f%%");
        ImGui::SliderInt("Glow layers", &cfg.glow_layers, 4, 16);
        ImGui::SliderFloat("Glow spread", &cfg.glow_spread, 0.0f, 32.0f, "%.1f px");
        ImGui::SliderFloat("Glow pulse speed", &cfg.glow_pulse_speed, 0.0f, 8.0f, "%.2f");
        color_row("Glow color", cfg.glow_color);
        ImGui::Checkbox("Inherit glow color from element", &cfg.glow_inherit_color);
        ImGui::Checkbox("Gradient glow", &cfg.glow_gradient);
        color_row("Glow accent color", cfg.glow_accent_color);
        ImGui::SliderFloat("Glow opacity", &cfg.glow_opacity, 0.0f, 1.0f, "%.2f");
        color_row("Outline color", cfg.outline_color);
        ImGui::SliderFloat("Outline thickness", &cfg.outline_thickness, 0.0f, 8.0f, "%.1f px");
        ImGui::TreePop();
    }

    if (ImGui::TreeNode("Effects / animation")) {
        int gm = static_cast<int>(cfg.gradient_mode);
        if (ImGui::Combo("Gradient mode", &gm, kGradientNames, IM_ARRAYSIZE(kGradientNames))) {
            cfg.gradient_mode = static_cast<GradientMode>(std::clamp(gm, 0, 2));
        }
        ImGui::Checkbox("Scanline overlay", &cfg.scanline_enabled);
        ImGui::SliderFloat("Scanline opacity", &cfg.scanline_opacity, 0.0f, 1.0f, "%.2f");
        ImGui::Checkbox("Pulse on damage", &cfg.pulse_on_damage);
        ImGui::SliderFloat("Pulse duration", &cfg.pulse_duration, 0.05f, 2.0f, "%.2f s");
        ImGui::SliderFloat("Fade speed", &cfg.fade_speed, 0.01f, 2.0f, "%.2f s");
        ImGui::Checkbox("Chromatic aberration", &cfg.chromatic_aberration);
        ImGui::SliderFloat("Animation speed", &cfg.animation_speed, 0.1f, 4.0f, "%.2f");
        ImGui::TreePop();
    }

    ImGui::Separator();
    if (ImGui::Button("Save ESP config")) esp.save_config();
    ImGui::SameLine();
    if (ImGui::Button("Load ESP config")) esp.load_config(config_path);
    ImGui::TextDisabled("config: %s", config_path.c_str());
}

// ---------------------------------------------------------------------------
// Esp public API
// ---------------------------------------------------------------------------
Esp::Esp() : impl_(std::make_unique<Impl>()) {}
Esp::~Esp() = default;
Esp::Esp(Esp&&) noexcept = default;
Esp& Esp::operator=(Esp&&) noexcept = default;

void Esp::set_reader(ReadMemoryFn reader) { impl_->reader = std::move(reader); }
void Esp::set_font(ImFont* mono_font) { impl_->mono_font = mono_font; }
void Esp::set_config_path(std::string path) { impl_->config_path = std::move(path); }
const std::string& Esp::config_path() const { return impl_->config_path; }

Config& Esp::config() { return impl_->cfg; }
const Config& Esp::config() const { return impl_->cfg; }

bool Esp::initialize(std::uintptr_t client_base, const std::string& config_path) {
    if (client_base == 0) return false;
    impl_->client_base = client_base;
    if (!config_path.empty()) impl_->config_path = config_path;
    if (!impl_->config_path.empty()) load_config(impl_->config_path);
    impl_->initialized = true;
    impl_->last_clock = now_seconds();
    return true;
}

void Esp::shutdown() {
    impl_->client_base = 0;
    impl_->initialized = false;
    impl_->states.clear();
}

bool Esp::load_config(const std::string& path) {
    if (path.empty()) return false;
    Config loaded = impl_->cfg;
    if (!load_config_file(path, loaded)) return false;
    impl_->cfg = std::move(loaded);
    return true;
}

bool Esp::save_config(const std::string& path) const {
    return save_config_file(path, impl_->cfg);
}

bool Esp::save_config() const {
    return save_config_file(impl_->config_path, impl_->cfg);
}

void Esp::render(float screen_w, float screen_h, float delta_time) {
    if (!impl_) return;
    impl_->render_impl(screen_w, screen_h, delta_time);
}

void Esp::render_settings_ui() {
    if (!impl_) return;
    draw_settings_section(impl_->cfg, impl_->config_path, *this);
}

} // namespace x3d::esp
