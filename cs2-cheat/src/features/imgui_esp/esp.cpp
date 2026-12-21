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
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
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

// Player bones (m_modelState bone array, 0x20 stride).
constexpr int kBonePelvis = 1;
constexpr int kBoneSpine0 = 2;
constexpr int kBoneSpine1 = 3;
constexpr int kBoneSpine2 = 4;
constexpr int kBoneChest = 5;
constexpr int kBoneHead = 6; // head = 6 * 0x20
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
    {kBonePelvis, kBoneSpine0},   {kBoneSpine0, kBoneSpine1},
    {kBoneSpine1, kBoneSpine2},   {kBoneSpine2, kBoneChest},
    {kBoneChest, kBoneHead},      {kBoneChest, kBoneShoulderL},
    {kBoneShoulderL, kBoneElbowL}, {kBoneElbowL, kBoneHandL},
    {kBoneChest, kBoneShoulderR}, {kBoneShoulderR, kBoneElbowR},
    {kBoneElbowR, kBoneHandR},    {kBonePelvis, kBoneHipL},
    {kBoneHipL, kBoneKneeL},      {kBoneKneeL, kBoneFootL},
    {kBonePelvis, kBoneHipR},     {kBoneHipR, kBoneKneeR},
    {kBoneKneeR, kBoneFootR},
};

// ---------------------------------------------------------------------------
// Small math / color utilities
// ---------------------------------------------------------------------------
float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

float ease_out_cubic(float t) {
    t = clamp01(t);
    const float inv = 1.0f - t;
    return 1.0f - inv * inv * inv;
}

Color mix_color(const Color& a, const Color& b, float t) {
    t = clamp01(t);
    return Color{a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t,
                 a.a + (b.a - a.a) * t};
}

Color with_alpha(const Color& c, float alpha) {
    Color out = c;
    out.a = clamp01(alpha);
    return out;
}

Color scale_alpha(const Color& c, float mul) {
    Color out = c;
    out.a = clamp01(c.a * mul);
    return out;
}

ImU32 to_u32(const Color& c, float extra_alpha = 1.0f) {
    const int r = static_cast<int>(std::lround(clamp01(c.r) * 255.0f));
    const int g = static_cast<int>(std::lround(clamp01(c.g) * 255.0f));
    const int b = static_cast<int>(std::lround(clamp01(c.b) * 255.0f));
    const int a = static_cast<int>(std::lround(clamp01(c.a * extra_alpha) * 255.0f));
    return IM_COL32(r, g, b, a);
}

double now_seconds() {
    using clock = std::chrono::steady_clock;
    return std::chrono::duration<double>(clock::now().time_since_epoch()).count();
}

std::string to_lower_ascii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim_ascii(const std::string& s) {
    std::size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    std::size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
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
// Stream-proof (OBS / Streamlabs) detection
// ---------------------------------------------------------------------------
bool contains_stream_name(const std::string& text) {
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
        std::ifstream file(std::string("/proc/") + ent->d_name + "/comm");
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
// World-to-screen
// ---------------------------------------------------------------------------
struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

inline Vec3 operator+(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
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
    if (cw < 0.01f) return out; // behind camera / degenerate clip W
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

float cross2d(const ImVec2& o, const ImVec2& a, const ImVec2& b) {
    return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
}

// Humanoid neon silhouette polygon fitted to the player's bounding box.
// Coordinates are normalized (x across box width, y from head top to feet).
std::vector<ImVec2> make_humanoid_silhouette(float bx, float by, float bw, float bh) {
    static const float kOutline[][2] = {
        {0.50f, 0.000f}, {0.61f, 0.012f}, {0.68f, 0.060f}, {0.68f, 0.120f},
        {0.61f, 0.175f}, {0.57f, 0.200f}, {0.76f, 0.225f}, {0.92f, 0.260f},
        {0.98f, 0.330f}, {0.99f, 0.450f}, {0.95f, 0.560f}, {0.90f, 0.610f},
        {0.84f, 0.590f}, {0.83f, 0.500f}, {0.83f, 0.390f}, {0.78f, 0.310f},
        {0.75f, 0.420f}, {0.72f, 0.520f}, {0.76f, 0.600f}, {0.81f, 0.720f},
        {0.82f, 0.860f}, {0.79f, 0.970f}, {0.72f, 1.000f}, {0.64f, 1.000f},
        {0.60f, 0.970f}, {0.59f, 0.840f}, {0.58f, 0.700f}, {0.54f, 0.660f},
        {0.46f, 0.660f}, {0.42f, 0.700f}, {0.41f, 0.840f}, {0.40f, 0.970f},
        {0.36f, 1.000f}, {0.28f, 1.000f}, {0.21f, 0.970f}, {0.18f, 0.860f},
        {0.19f, 0.720f}, {0.24f, 0.600f}, {0.28f, 0.520f}, {0.25f, 0.420f},
        {0.22f, 0.310f}, {0.17f, 0.390f}, {0.17f, 0.500f}, {0.16f, 0.590f},
        {0.10f, 0.610f}, {0.05f, 0.560f}, {0.01f, 0.450f}, {0.02f, 0.330f},
        {0.08f, 0.260f}, {0.24f, 0.225f}, {0.43f, 0.200f}, {0.39f, 0.175f},
        {0.32f, 0.120f}, {0.32f, 0.060f}, {0.39f, 0.012f},
    };
    std::vector<ImVec2> poly;
    poly.reserve(sizeof(kOutline) / sizeof(kOutline[0]));
    for (const auto& pt : kOutline) {
        poly.push_back(ImVec2{bx + pt[0] * bw, by + pt[1] * bh});
    }
    return poly;
}

float polygon_area(const std::vector<ImVec2>& poly) {
    float area = 0.0f;
    const std::size_t n = poly.size();
    for (std::size_t i = 0; i < n; ++i) {
        const ImVec2& a = poly[i];
        const ImVec2& b = poly[(i + 1) % n];
        area += a.x * b.y - b.x * a.y;
    }
    return area * 0.5f;
}

bool point_in_triangle(const ImVec2& p, const ImVec2& a, const ImVec2& b, const ImVec2& c) {
    const float c1 = cross2d(a, b, p);
    const float c2 = cross2d(b, c, p);
    const float c3 = cross2d(c, a, p);
    return c1 >= -1e-4f && c2 >= -1e-4f && c3 >= -1e-4f;
}

// Ear-clipping triangulation for a simple concave polygon. Each triangle is
// emitted as 3 ImVec2 points for AddConvexPolyFilled (non-overlapping fill).
void triangulate_polygon(const std::vector<ImVec2>& poly,
                         std::vector<std::array<ImVec2, 3>>& out) {
    out.clear();
    if (poly.size() < 3) return;
    std::vector<ImVec2> pts = poly;
    if (polygon_area(pts) < 0.0f) std::reverse(pts.begin(), pts.end());
    std::vector<int> idx(pts.size());
    for (std::size_t i = 0; i < pts.size(); ++i) idx[i] = static_cast<int>(i);
    int guard = static_cast<int>(pts.size()) * static_cast<int>(pts.size()) + 8;
    while (idx.size() > 3 && guard-- > 0) {
        bool clipped = false;
        const int n = static_cast<int>(idx.size());
        for (int i = 0; i < n; ++i) {
            const int ia = idx[(i + n - 1) % n];
            const int ib = idx[i];
            const int ic = idx[(i + 1) % n];
            const ImVec2& a = pts[static_cast<std::size_t>(ia)];
            const ImVec2& b = pts[static_cast<std::size_t>(ib)];
            const ImVec2& c = pts[static_cast<std::size_t>(ic)];
            if (cross2d(a, b, c) <= 1e-4f) continue; // reflex or degenerate
            bool contains = false;
            for (int j = 0; j < n; ++j) {
                const int ij = idx[static_cast<std::size_t>(j)];
                if (ij == ia || ij == ib || ij == ic) continue;
                if (point_in_triangle(pts[static_cast<std::size_t>(ij)], a, b, c)) {
                    contains = true;
                    break;
                }
            }
            if (contains) continue;
            out.push_back({a, b, c});
            idx.erase(idx.begin() + i);
            clipped = true;
            break;
        }
        if (!clipped) break;
    }
    if (idx.size() == 3) {
        out.push_back({pts[static_cast<std::size_t>(idx[0])],
                       pts[static_cast<std::size_t>(idx[1])],
                       pts[static_cast<std::size_t>(idx[2])]});
    } else if (idx.size() > 3) {
        // Degenerate fallback: triangle fan.
        for (std::size_t j = 1; j + 1 < idx.size(); ++j) {
            out.push_back({pts[static_cast<std::size_t>(idx[0])],
                           pts[static_cast<std::size_t>(idx[j])],
                           pts[static_cast<std::size_t>(idx[j + 1])]});
        }
    }
}

// ---------------------------------------------------------------------------
// Weapon names and vector icon classes
// ---------------------------------------------------------------------------
enum class WeaponClass : int { Rifle = 0, Sniper, Pistol, Knife, Smg, Shotgun, Generic };

struct WeaponInfo {
    const char* name;
    WeaponClass cls;
};

WeaponInfo weapon_info_for(int def_index) {
    switch (def_index) {
        case 1: return {"Desert Eagle", WeaponClass::Pistol};
        case 2: return {"Dual Berettas", WeaponClass::Pistol};
        case 3: return {"Five-SeveN", WeaponClass::Pistol};
        case 4: return {"Glock-18", WeaponClass::Pistol};
        case 7: return {"AK-47", WeaponClass::Rifle};
        case 8: return {"AUG", WeaponClass::Rifle};
        case 9: return {"AWP", WeaponClass::Sniper};
        case 10: return {"FAMAS", WeaponClass::Rifle};
        case 11: return {"G3SG1", WeaponClass::Sniper};
        case 13: return {"Galil AR", WeaponClass::Rifle};
        case 14: return {"M4A4", WeaponClass::Rifle};
        case 16: return {"M4A1-S", WeaponClass::Rifle};
        case 17: return {"MAC-10", WeaponClass::Smg};
        case 19: return {"P90", WeaponClass::Smg};
        case 20: return {"MAG-7", WeaponClass::Shotgun};
        case 23: return {"MP5-SD", WeaponClass::Smg};
        case 24: return {"UMP-45", WeaponClass::Smg};
        case 25: return {"XM1014", WeaponClass::Shotgun};
        case 26: return {"PP-Bizon", WeaponClass::Smg};
        case 27: return {"MAG-7", WeaponClass::Shotgun};
        case 28: return {"Negev", WeaponClass::Rifle};
        case 29: return {"Sawed-Off", WeaponClass::Shotgun};
        case 30: return {"Tec-9", WeaponClass::Pistol};
        case 31: return {"Zeus x27", WeaponClass::Pistol};
        case 32: return {"P2000", WeaponClass::Pistol};
        case 33: return {"MP7", WeaponClass::Smg};
        case 34: return {"MP9", WeaponClass::Smg};
        case 35: return {"Nova", WeaponClass::Shotgun};
        case 36: return {"P250", WeaponClass::Pistol};
        case 38: return {"SCAR-20", WeaponClass::Sniper};
        case 39: return {"SG 553", WeaponClass::Rifle};
        case 40: return {"SSG 08", WeaponClass::Sniper};
        case 42: return {"Knife", WeaponClass::Knife};
        case 59: return {"Knife", WeaponClass::Knife};
        case 60: return {"M4A1-S", WeaponClass::Rifle};
        case 61: return {"USP-S", WeaponClass::Pistol};
        case 63: return {"CZ75-Auto", WeaponClass::Pistol};
        case 64: return {"R8 Revolver", WeaponClass::Pistol};
        case 43: return {"Flashbang", WeaponClass::Generic};
        case 44: return {"HE Grenade", WeaponClass::Generic};
        case 45: return {"Smoke Grenade", WeaponClass::Generic};
        case 46: return {"Molotov", WeaponClass::Generic};
        case 47: return {"Decoy Grenade", WeaponClass::Generic};
        case 48: return {"Incendiary", WeaponClass::Generic};
        case 49: return {"C4 Explosive", WeaponClass::Generic};
        default: return {"Weapon", WeaponClass::Generic};
    }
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
    return trim_ascii(out);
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

Color color_from_json_value(const nlohmann::json& j, const Color& fallback) {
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
        } else if (j.is_array() && (j.size() == 3 || j.size() == 4)) {
            Color c = fallback;
            c.r = clamp01(j[0].get<float>());
            c.g = clamp01(j[1].get<float>());
            c.b = clamp01(j[2].get<float>());
            if (j.size() == 4) c.a = clamp01(j[3].get<float>());
            return c;
        } else if (j.is_object()) {
            Color c = fallback;
            c.r = clamp01(j.value("r", c.r));
            c.g = clamp01(j.value("g", c.g));
            c.b = clamp01(j.value("b", c.b));
            c.a = clamp01(j.value("a", c.a));
            return c;
        }
    } catch (...) {
    }
    return fallback;
}

bool json_bool(const nlohmann::json& j, const char* key, bool fallback) {
    const auto it = j.find(key);
    if (it == j.end()) return fallback;
    try {
        if (it->is_boolean()) return it->get<bool>();
        if (it->is_number()) return it->get<double>() != 0.0;
    } catch (...) {
    }
    return fallback;
}

float json_float(const nlohmann::json& j, const char* key, float fallback, float lo, float hi) {
    const auto it = j.find(key);
    if (it == j.end()) return fallback;
    try {
        if (it->is_number()) return clampf(it->get<float>(), lo, hi);
    } catch (...) {
    }
    return fallback;
}

int json_int(const nlohmann::json& j, const char* key, int fallback, int lo, int hi) {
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

std::uintptr_t json_uptr(const nlohmann::json& j, const char* key, std::uintptr_t fallback,
                         const char* alias = nullptr) {
    const nlohmann::json::const_iterator it =
        j.find(key) != j.end() ? j.find(key) : (alias != nullptr ? j.find(alias) : j.end());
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

Color json_color(const nlohmann::json& j, const char* key, const Color& fallback) {
    const auto it = j.find(key);
    if (it == j.end()) return fallback;
    return color_from_json_value(*it, fallback);
}

const char* box_style_name(BoxStyle s) { return s == BoxStyle::Corner ? "corner" : "full"; }
BoxStyle box_style_from(const nlohmann::json& j, const char* key, BoxStyle fallback) {
    const auto it = j.find(key);
    if (it == j.end()) return fallback;
    try {
        if (it->is_number()) {
            return static_cast<BoxStyle>(std::clamp(it->get<int>(), 0, 1));
        }
        const std::string s = to_lower_ascii(it->get<std::string>());
        if (s == "corner") return BoxStyle::Corner;
        if (s == "full") return BoxStyle::Full;
    } catch (...) {
    }
    return fallback;
}

HealthPosition health_pos_from(const nlohmann::json& j, const char* key,
                               HealthPosition fallback) {
    const auto it = j.find(key);
    if (it == j.end()) return fallback;
    try {
        if (it->is_number()) {
            return static_cast<HealthPosition>(std::clamp(it->get<int>(), 0, 3));
        }
        const std::string s = to_lower_ascii(it->get<std::string>());
        if (s == "bottom") return HealthPosition::Bottom;
        if (s == "top") return HealthPosition::Top;
        if (s == "left") return HealthPosition::Left;
        if (s == "right") return HealthPosition::Right;
    } catch (...) {
    }
    return fallback;
}

HealthColorMode health_mode_from(const nlohmann::json& j, const char* key,
                                 HealthColorMode fallback) {
    const auto it = j.find(key);
    if (it == j.end()) return fallback;
    try {
        if (it->is_number()) {
            return static_cast<HealthColorMode>(std::clamp(it->get<int>(), 0, 1));
        }
        const std::string s = to_lower_ascii(it->get<std::string>());
        if (s == "gradient" || s == "dynamic") return HealthColorMode::Gradient;
        if (s == "static") return HealthColorMode::Static;
    } catch (...) {
    }
    return fallback;
}

WeaponMode weapon_mode_from(const nlohmann::json& j, const char* key, WeaponMode fallback) {
    const auto it = j.find(key);
    if (it == j.end()) return fallback;
    try {
        if (it->is_number()) {
            return static_cast<WeaponMode>(std::clamp(it->get<int>(), 0, 1));
        }
        const std::string s = to_lower_ascii(it->get<std::string>());
        if (s == "icon") return WeaponMode::Icon;
        if (s == "text") return WeaponMode::Text;
    } catch (...) {
    }
    return fallback;
}

DistanceFormat distance_format_from(const nlohmann::json& j, const char* key,
                                    DistanceFormat fallback) {
    const auto it = j.find(key);
    if (it == j.end()) return fallback;
    try {
        if (it->is_number()) {
            return static_cast<DistanceFormat>(std::clamp(it->get<int>(), 0, 1));
        }
        const std::string s = to_lower_ascii(it->get<std::string>());
        if (s == "ft" || s == "feet") return DistanceFormat::Feet;
        if (s == "m" || s == "meters") return DistanceFormat::Meters;
    } catch (...) {
    }
    return fallback;
}

nlohmann::json config_to_json(const Config& c) {
    using nlohmann::json;
    json j;
    j["version"] = 2;

    json general;
    general["enabled"] = c.enabled;
    general["team_check"] = c.team_check;
    general["visible_check"] = c.visible_check;
    general["dormant_check"] = c.dormant_check;
    general["ignore_dead"] = c.ignore_dead;
    general["max_distance"] = c.max_distance;
    general["stream_proof"] = c.stream_proof;
    general["invisible_opacity"] = c.invisible_opacity;
    general["accent_color"] = color_to_hex(c.accent_color);
    j["general"] = general;

    json box;
    box["enabled"] = c.box_enabled;
    box["style"] = box_style_name(static_cast<BoxStyle>(c.box_style));
    box["thickness"] = c.box_thickness;
    box["glow"] = c.box_glow;
    box["glow_strength"] = c.box_glow_strength;
    box["color"] = color_to_hex(c.box_color);
    box["target_color"] = color_to_hex(c.box_target_color);
    box["opacity"] = c.box_opacity;
    j["box"] = box;

    json sil;
    sil["enabled"] = c.silhouette_enabled;
    sil["enemy_color"] = color_to_hex(c.silhouette_enemy_color);
    sil["enemy_alpha"] = c.silhouette_enemy_alpha;
    sil["team_color"] = color_to_hex(c.silhouette_team_color);
    sil["team_alpha"] = c.silhouette_team_alpha;
    sil["outline"] = c.silhouette_outline;
    sil["outline_thickness"] = c.silhouette_outline_thickness;
    sil["outline_layers"] = c.silhouette_outline_layers;
    sil["outline_color"] = color_to_hex(c.silhouette_outline_color);
    sil["outline_strength"] = c.silhouette_outline_strength;
    j["silhouette"] = sil;

    json health;
    health["enabled"] = c.health_enabled;
    health["position"] = c.health_position;
    health["width"] = c.health_width;
    health["show_number"] = c.health_show_number;
    health["color_mode"] = c.health_color_mode;
    health["color"] = color_to_hex(c.health_color);
    health["opacity"] = c.health_opacity;
    j["health"] = health;

    json name;
    name["enabled"] = c.name_enabled;
    name["size"] = c.name_size;
    name["color"] = color_to_hex(c.name_color);
    name["opacity"] = c.name_opacity;
    name["shadow"] = c.name_shadow;
    name["outline"] = c.name_outline;
    name["outline_thickness"] = c.name_outline_thickness;
    name["shadow_opacity"] = c.name_shadow_opacity;
    j["name"] = name;

    json weapon;
    weapon["enabled"] = c.weapon_enabled;
    weapon["mode"] = c.weapon_mode;
    weapon["size"] = c.weapon_size;
    weapon["color"] = color_to_hex(c.weapon_color);
    weapon["opacity"] = c.weapon_opacity;
    weapon["shadow"] = c.weapon_shadow;
    j["weapon"] = weapon;

    json dist;
    dist["enabled"] = c.distance_enabled;
    dist["format"] = c.distance_format;
    dist["size"] = c.distance_size;
    dist["color"] = color_to_hex(c.distance_color);
    dist["opacity"] = c.distance_opacity;
    dist["shadow"] = c.distance_shadow;
    j["distance"] = dist;

    json skel;
    skel["enabled"] = c.skeleton_enabled;
    skel["thickness"] = c.skeleton_thickness;
    skel["enemy_color"] = color_to_hex(c.skeleton_enemy_color);
    skel["team_color"] = color_to_hex(c.skeleton_team_color);
    skel["opacity"] = c.skeleton_opacity;
    skel["joints"] = c.skeleton_joints;
    skel["joint_size"] = c.skeleton_joint_size;
    j["skeleton"] = skel;

    json offsets;
    offsets["dwEntityList"] = c.offsets.dwEntityList;
    offsets["dwViewMatrix"] = c.offsets.dwViewMatrix;
    offsets["dwLocalPlayerPawn"] = c.offsets.dwLocalPlayerPawn;
    offsets["m_iHealth"] = c.offsets.m_iHealth;
    offsets["m_iTeamNum"] = c.offsets.m_iTeamNum;
    offsets["m_iLifeState"] = c.offsets.m_iLifeState;
    offsets["m_bDormant"] = c.offsets.m_bDormant;
    offsets["m_pGameSceneNode"] = c.offsets.m_pGameSceneNode;
    offsets["m_vecOrigin"] = c.offsets.m_vecOrigin;
    offsets["m_hPlayerPawn"] = c.offsets.m_hPlayerPawn;
    offsets["m_iszPlayerName"] = c.offsets.m_iszPlayerName;
    offsets["m_entitySpottedState"] = c.offsets.m_entitySpottedState;
    offsets["m_bSpotted"] = c.offsets.m_bSpotted;
    offsets["m_pWeaponServices"] = c.offsets.m_pWeaponServices;
    offsets["m_hActiveWeapon"] = c.offsets.m_hActiveWeapon;
    offsets["m_iItemDefinitionIndex"] = c.offsets.m_iItemDefinitionIndex;
    offsets["m_modelState"] = c.offsets.m_modelState;
    offsets["m_boneArray"] = c.offsets.m_boneArray;
    offsets["bone_stride"] = c.offsets.bone_stride;
    offsets["head_bone"] = c.offsets.head_bone;
    j["offsets"] = offsets;

    json panels = json::array();
    for (bool open : c.panel_open) panels.push_back(open);
    j["ui"] = {{"panel_open", panels}};
    return j;
}

void config_from_json(const nlohmann::json& j, Config& c) {
    if (!j.is_object()) return;
    nlohmann::json empty = nlohmann::json::object();

    const auto section = [&j, &empty](const char* key) -> const nlohmann::json& {
        const auto it = j.find(key);
        return it != j.end() && it->is_object() ? *it : empty;
    };

    const nlohmann::json& g = section("general");
    c.enabled = json_bool(g, "enabled", c.enabled);
    c.team_check = json_bool(g, "team_check", c.team_check);
    c.visible_check = json_bool(g, "visible_check", c.visible_check);
    c.dormant_check = json_bool(g, "dormant_check", c.dormant_check);
    c.ignore_dead = json_bool(g, "ignore_dead", c.ignore_dead);
    c.max_distance = json_float(g, "max_distance", c.max_distance, 10.0f, 5000.0f);
    c.stream_proof = json_bool(g, "stream_proof", c.stream_proof);
    c.invisible_opacity = json_float(g, "invisible_opacity", c.invisible_opacity, 0.0f, 1.0f);
    c.accent_color = json_color(g, "accent_color", c.accent_color);

    const nlohmann::json& b = section("box");
    c.box_enabled = json_bool(b, "enabled", c.box_enabled);
    c.box_style = static_cast<int>(box_style_from(b, "style", static_cast<BoxStyle>(c.box_style)));
    c.box_thickness = json_float(b, "thickness", c.box_thickness, 0.5f, 8.0f);
    c.box_glow = json_bool(b, "glow", c.box_glow);
    c.box_glow_strength = json_float(b, "glow_strength", c.box_glow_strength, 0.0f, 2.0f);
    c.box_color = json_color(b, "color", c.box_color);
    c.box_target_color = json_color(b, "target_color", c.box_target_color);
    c.box_opacity = json_float(b, "opacity", c.box_opacity, 0.0f, 1.0f);

    const nlohmann::json& s = section("silhouette");
    c.silhouette_enabled = json_bool(s, "enabled", c.silhouette_enabled);
    c.silhouette_enemy_color = json_color(s, "enemy_color", c.silhouette_enemy_color);
    c.silhouette_enemy_alpha =
        json_float(s, "enemy_alpha", c.silhouette_enemy_alpha, 0.0f, 1.0f);
    c.silhouette_team_color = json_color(s, "team_color", c.silhouette_team_color);
    c.silhouette_team_alpha =
        json_float(s, "team_alpha", c.silhouette_team_alpha, 0.0f, 1.0f);
    c.silhouette_outline = json_bool(s, "outline", c.silhouette_outline);
    c.silhouette_outline_thickness =
        json_float(s, "outline_thickness", c.silhouette_outline_thickness, 1.0f, 10.0f);
    c.silhouette_outline_layers =
        json_float(s, "outline_layers", c.silhouette_outline_layers, 1.0f, 16.0f);
    c.silhouette_outline_color =
        json_color(s, "outline_color", c.silhouette_outline_color);
    c.silhouette_outline_strength =
        json_float(s, "outline_strength", c.silhouette_outline_strength, 0.0f, 1.5f);

    const nlohmann::json& h = section("health");
    c.health_enabled = json_bool(h, "enabled", c.health_enabled);
    c.health_position = static_cast<int>(
        health_pos_from(h, "position", static_cast<HealthPosition>(c.health_position)));
    c.health_width = json_float(h, "width", c.health_width, 1.0f, 20.0f);
    c.health_show_number = json_bool(h, "show_number", c.health_show_number);
    c.health_color_mode = static_cast<int>(
        health_mode_from(h, "color_mode", static_cast<HealthColorMode>(c.health_color_mode)));
    c.health_color = json_color(h, "color", c.health_color);
    c.health_opacity = json_float(h, "opacity", c.health_opacity, 0.0f, 1.0f);

    const nlohmann::json& n = section("name");
    c.name_enabled = json_bool(n, "enabled", c.name_enabled);
    c.name_size = json_float(n, "size", c.name_size, 8.0f, 36.0f);
    c.name_color = json_color(n, "color", c.name_color);
    c.name_opacity = json_float(n, "opacity", c.name_opacity, 0.0f, 1.0f);
    c.name_shadow = json_bool(n, "shadow", c.name_shadow);
    c.name_outline = json_bool(n, "outline", c.name_outline);
    c.name_outline_thickness =
        json_float(n, "outline_thickness", c.name_outline_thickness, 0.0f, 4.0f);
    c.name_shadow_opacity =
        json_float(n, "shadow_opacity", c.name_shadow_opacity, 0.0f, 1.0f);

    const nlohmann::json& w = section("weapon");
    c.weapon_enabled = json_bool(w, "enabled", c.weapon_enabled);
    c.weapon_mode = static_cast<int>(
        weapon_mode_from(w, "mode", static_cast<WeaponMode>(c.weapon_mode)));
    c.weapon_size = json_float(w, "size", c.weapon_size, 8.0f, 36.0f);
    c.weapon_color = json_color(w, "color", c.weapon_color);
    c.weapon_opacity = json_float(w, "opacity", c.weapon_opacity, 0.0f, 1.0f);
    c.weapon_shadow = json_bool(w, "shadow", c.weapon_shadow);

    const nlohmann::json& d = section("distance");
    c.distance_enabled = json_bool(d, "enabled", c.distance_enabled);
    c.distance_format = static_cast<int>(
        distance_format_from(d, "format", static_cast<DistanceFormat>(c.distance_format)));
    c.distance_size = json_float(d, "size", c.distance_size, 8.0f, 28.0f);
    c.distance_color = json_color(d, "color", c.distance_color);
    c.distance_opacity = json_float(d, "opacity", c.distance_opacity, 0.0f, 1.0f);
    c.distance_shadow = json_bool(d, "shadow", c.distance_shadow);

    const nlohmann::json& sk = section("skeleton");
    c.skeleton_enabled = json_bool(sk, "enabled", c.skeleton_enabled);
    c.skeleton_thickness = json_float(sk, "thickness", c.skeleton_thickness, 0.5f, 8.0f);
    c.skeleton_enemy_color = json_color(sk, "enemy_color", c.skeleton_enemy_color);
    c.skeleton_team_color = json_color(sk, "team_color", c.skeleton_team_color);
    c.skeleton_opacity = json_float(sk, "opacity", c.skeleton_opacity, 0.0f, 1.0f);
    c.skeleton_joints = json_bool(sk, "joints", c.skeleton_joints);
    c.skeleton_joint_size = json_float(sk, "joint_size", c.skeleton_joint_size, 1.0f, 8.0f);

    const auto off_it = j.find("offsets");
    if (off_it != j.end() && off_it->is_object()) {
        const nlohmann::json& o = *off_it;
        Offsets def;
        c.offsets.dwEntityList = json_uptr(o, "dwEntityList", def.dwEntityList);
        c.offsets.dwViewMatrix = json_uptr(o, "dwViewMatrix", def.dwViewMatrix);
        c.offsets.dwLocalPlayerPawn = json_uptr(o, "dwLocalPlayerPawn", def.dwLocalPlayerPawn);
        c.offsets.m_iHealth = json_uptr(o, "m_iHealth", def.m_iHealth);
        c.offsets.m_iTeamNum = json_uptr(o, "m_iTeamNum", def.m_iTeamNum);
        c.offsets.m_iLifeState =
            json_uptr(o, "m_iLifeState", def.m_iLifeState, "m_lifeState");
        c.offsets.m_bDormant = json_uptr(o, "m_bDormant", def.m_bDormant);
        c.offsets.m_pGameSceneNode = json_uptr(o, "m_pGameSceneNode", def.m_pGameSceneNode);
        c.offsets.m_vecOrigin = json_uptr(o, "m_vecOrigin", def.m_vecOrigin, "m_vecAbsOrigin");
        c.offsets.m_hPlayerPawn = json_uptr(o, "m_hPlayerPawn", def.m_hPlayerPawn);
        c.offsets.m_iszPlayerName = json_uptr(o, "m_iszPlayerName", def.m_iszPlayerName);
        c.offsets.m_entitySpottedState =
            json_uptr(o, "m_entitySpottedState", def.m_entitySpottedState);
        c.offsets.m_bSpotted = json_uptr(o, "m_bSpotted", def.m_bSpotted);
        c.offsets.m_pWeaponServices =
            json_uptr(o, "m_pWeaponServices", def.m_pWeaponServices);
        c.offsets.m_hActiveWeapon = json_uptr(o, "m_hActiveWeapon", def.m_hActiveWeapon);
        c.offsets.m_iItemDefinitionIndex =
            json_uptr(o, "m_iItemDefinitionIndex", def.m_iItemDefinitionIndex);
        c.offsets.m_modelState = json_uptr(o, "m_modelState", def.m_modelState);
        c.offsets.m_boneArray = json_uptr(o, "m_boneArray", def.m_boneArray);
        c.offsets.bone_stride = json_uptr(o, "bone_stride", def.bone_stride);
        c.offsets.head_bone = json_int(o, "head_bone", def.head_bone, 0, kMaxBones - 1);
    }

    const auto ui_it = j.find("ui");
    if (ui_it != j.end() && ui_it->is_object()) {
        const auto panels = ui_it->find("panel_open");
        if (panels != ui_it->end() && panels->is_array()) {
            for (std::size_t i = 0; i < kGroupCount && i < panels->size(); ++i) {
                try {
                    if ((*panels)[i].is_boolean()) {
                        c.panel_open[i] = (*panels)[i].get<bool>();
                    }
                } catch (...) {
                }
            }
        }
    }
}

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
// ESP drawing helpers
// ---------------------------------------------------------------------------
struct BoxRect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    float right() const { return x + w; }
    float bottom() const { return y + h; }
};

Color health_gradient_color(float pct, float alpha) {
    const Color red{1.0f, 0.10f, 0.24f, alpha};
    const Color yellow{1.0f, 0.90f, 0.0f, alpha};
    const Color green{0.0f, 1.0f, 0.40f, alpha};
    pct = clamp01(pct);
    if (pct <= 0.5f) return mix_color(red, yellow, pct / 0.5f);
    return mix_color(yellow, green, (pct - 0.5f) / 0.5f);
}

void draw_glow_rect(ImDrawList* dl, const Config& cfg, const ImVec2& mn, const ImVec2& mx,
                    ImU32 color, float strength, float rounding = 0.0f) {
    if (!cfg.box_glow || strength <= 0.01f) return;
    const ImVec4 c = ImGui::ColorConvertU32ToFloat4(color);
    for (int i = 3; i >= 1; --i) {
        const float expand = static_cast<float>(i) * 1.6f;
        const float a = 0.18f * strength * (1.0f - static_cast<float>(i) / 4.0f) * c.w;
        dl->AddRect(ImVec2{mn.x - expand, mn.y - expand}, ImVec2{mx.x + expand, mx.y + expand},
                    to_u32(Color{c.x, c.y, c.z, a}), rounding + expand, 0, 1.5f);
    }
}

void draw_text_styled(ImDrawList* dl, ImFont* font, const ImVec2& pos, float size,
                      const std::string& text, const Color& color, bool shadow, bool outline,
                      float outline_thickness, float shadow_opacity) {
    if (text.empty() || font == nullptr) return;
    if (outline) {
        const float t = std::max(0.5f, outline_thickness);
        const Color oc{0.0f, 0.0f, 0.0f, 0.90f * color.a};
        static const float kDirs[8][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1},
                                          {-0.7f, -0.7f}, {0.7f, -0.7f},
                                          {-0.7f, 0.7f}, {0.7f, 0.7f}};
        for (const auto& dir : kDirs) {
            dl->AddText(font, size, ImVec2{pos.x + dir[0] * t, pos.y + dir[1] * t},
                        to_u32(oc), text.c_str());
        }
    }
    if (shadow) {
        const float off = 1.25f;
        const Color sc{0.0f, 0.0f, 0.0f, clamp01(shadow_opacity) * color.a};
        dl->AddText(font, size, ImVec2{pos.x + off, pos.y + off}, to_u32(sc), text.c_str());
    }
    dl->AddText(font, size, pos, to_u32(color), text.c_str());
}

ImVec2 text_size(ImFont* font, float size, const std::string& text) {
    if (font == nullptr || text.empty()) return ImVec2{0.0f, 0.0f};
    return font->CalcTextSizeA(size, FLT_MAX, 0.0f, text.c_str());
}

// Draw a compact white vector weapon silhouette (used when mode == Icon).
void draw_weapon_icon(ImDrawList* dl, float cx, float top_y, float size, WeaponClass cls,
                      const Color& color, bool shadow) {
    const float s = std::max(4.0f, size * 0.90f);
    const float cy = top_y + s * 0.55f;
    struct P {
        float x;
        float y;
    };
    auto draw_set = [&](const ImU32 col, float ox, float oy) {
        auto fill = [&](std::initializer_list<P> pts) {
            ImVec2 buf[16];
            int n = 0;
            for (const P& p : pts) {
                if (n >= 16) break;
                buf[n++] = ImVec2{cx + p.x * s + ox, cy + p.y * s + oy};
            }
            if (n >= 3) dl->AddConvexPolyFilled(buf, n, col);
        };
        switch (cls) {
            case WeaponClass::Sniper:
                fill({{-1.45f, 0.02f}, {-1.05f, -0.20f}, {-0.55f, -0.18f}, {-0.50f, 0.14f},
                      {-1.05f, 0.24f}, {-1.45f, 0.16f}});
                fill({{-0.55f, -0.14f}, {0.85f, -0.14f}, {0.85f, 0.10f}, {-0.55f, 0.10f}});
                fill({{0.85f, -0.06f}, {1.75f, -0.06f}, {1.75f, 0.02f}, {0.85f, 0.04f}});
                fill({{-0.10f, 0.10f}, {0.16f, 0.10f}, {0.22f, 0.44f}, {0.02f, 0.46f}});
                fill({{-0.38f, 0.10f}, {-0.18f, 0.10f}, {-0.26f, 0.42f}, {-0.48f, 0.42f}});
                fill({{-0.42f, -0.38f}, {0.42f, -0.38f}, {0.42f, -0.24f}, {-0.42f, -0.24f}});
                fill({{0.42f, -0.36f}, {0.56f, -0.36f}, {0.56f, -0.26f}, {0.42f, -0.26f}});
                break;
            case WeaponClass::Pistol:
                fill({{-0.80f, -0.22f}, {0.72f, -0.22f}, {0.72f, 0.02f}, {-0.80f, 0.02f}});
                fill({{0.72f, -0.16f}, {0.90f, -0.16f}, {0.90f, -0.06f}, {0.72f, -0.06f}});
                fill({{-0.62f, 0.02f}, {0.02f, 0.02f}, {-0.16f, 0.58f}, {-0.70f, 0.58f}});
                fill({{-0.22f, 0.04f}, {0.08f, 0.04f}, {0.08f, 0.16f}, {-0.22f, 0.16f}});
                break;
            case WeaponClass::Knife:
                fill({{-1.25f, -0.06f}, {-0.68f, -0.06f}, {-0.68f, 0.20f}, {-1.25f, 0.20f}});
                fill({{-0.68f, -0.10f}, {0.55f, -0.26f}, {1.35f, 0.02f}, {0.55f, 0.20f},
                      {-0.68f, 0.14f}});
                fill({{-0.96f, 0.20f}, {-0.86f, 0.20f}, {-0.86f, 0.40f}, {-0.96f, 0.40f}});
                break;
            case WeaponClass::Smg:
                fill({{-0.95f, -0.12f}, {-0.62f, -0.24f}, {-0.52f, -0.12f}, {-0.52f, 0.10f},
                      {-0.95f, 0.16f}});
                fill({{-0.55f, -0.18f}, {0.62f, -0.18f}, {0.62f, 0.10f}, {-0.55f, 0.10f}});
                fill({{0.62f, -0.06f}, {0.95f, -0.06f}, {0.95f, 0.02f}, {0.62f, 0.04f}});
                fill({{-0.02f, 0.10f}, {0.22f, 0.10f}, {0.28f, 0.50f}, {0.05f, 0.52f}});
                fill({{-0.34f, 0.10f}, {-0.14f, 0.10f}, {-0.24f, 0.44f}, {-0.44f, 0.44f}});
                break;
            case WeaponClass::Shotgun:
                fill({{-1.35f, 0.02f}, {-0.95f, -0.20f}, {-0.45f, -0.18f}, {-0.42f, 0.14f},
                      {-0.95f, 0.22f}, {-1.35f, 0.16f}});
                fill({{-0.45f, -0.12f}, {1.35f, -0.12f}, {1.35f, 0.06f}, {-0.45f, 0.10f}});
                fill({{0.10f, 0.06f}, {0.70f, 0.06f}, {0.70f, 0.18f}, {0.10f, 0.18f}});
                fill({{-0.38f, 0.10f}, {-0.16f, 0.10f}, {-0.28f, 0.40f}, {-0.50f, 0.40f}});
                break;
            case WeaponClass::Generic:
                fill({{-1.05f, -0.04f}, {-0.72f, -0.18f}, {-0.25f, -0.14f}, {-0.22f, 0.14f},
                      {-0.72f, 0.20f}, {-1.05f, 0.14f}});
                fill({{-0.25f, -0.12f}, {0.78f, -0.12f}, {0.78f, 0.08f}, {-0.25f, 0.08f}});
                fill({{0.78f, -0.04f}, {1.15f, -0.04f}, {1.15f, 0.02f}, {0.78f, 0.03f}});
                fill({{-0.05f, 0.08f}, {0.16f, 0.08f}, {0.10f, 0.38f}, {-0.10f, 0.38f}});
                break;
            case WeaponClass::Rifle:
            default:
                fill({{-1.28f, -0.02f}, {-0.96f, -0.24f}, {-0.50f, -0.20f}, {-0.46f, 0.14f},
                      {-0.96f, 0.24f}, {-1.28f, 0.16f}});
                fill({{-0.50f, -0.18f}, {0.62f, -0.18f}, {0.62f, 0.10f}, {-0.50f, 0.10f}});
                fill({{0.50f, -0.12f}, {1.02f, -0.12f}, {1.02f, 0.06f}, {0.50f, 0.08f}});
                fill({{1.02f, -0.06f}, {1.50f, -0.06f}, {1.50f, 0.01f}, {1.02f, 0.04f}});
                fill({{-0.08f, 0.10f}, {0.20f, 0.10f}, {0.32f, 0.55f}, {0.06f, 0.58f}});
                fill({{-0.36f, 0.10f}, {-0.14f, 0.10f}, {-0.26f, 0.50f}, {-0.50f, 0.50f}});
                fill({{-0.04f, -0.30f}, {0.32f, -0.30f}, {0.32f, -0.18f}, {-0.04f, -0.18f}});
                break;
        }
    };
    if (shadow) {
        const Color sc{0.0f, 0.0f, 0.0f, 0.85f * color.a};
        draw_set(to_u32(sc), 1.25f, 1.25f);
    }
    draw_set(to_u32(color), 0.0f, 0.0f);
}

void draw_silhouette(ImDrawList* dl, const Config& cfg, const std::vector<ImVec2>& poly,
                     bool teammate, float alpha_mul) {
    if (!cfg.silhouette_enabled || poly.size() < 3) return;
    const float dim = clamp01(alpha_mul);
    Color fill = teammate ? cfg.silhouette_team_color : cfg.silhouette_enemy_color;
    fill.a = clamp01((teammate ? cfg.silhouette_team_alpha : cfg.silhouette_enemy_alpha) * dim);

    if (fill.a > 0.002f) {
        std::vector<std::array<ImVec2, 3>> tris;
        triangulate_polygon(poly, tris);
        // Non-antialiased shared edges avoid visible seams between triangles;
        // fill uses AddConvexPolyFilled as required by the silhouette mask.
        const ImDrawListFlags saved_flags = dl->Flags;
        dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;
        const ImU32 fill_u32 = to_u32(fill);
        for (const auto& tri : tris) {
            dl->AddConvexPolyFilled(tri.data(), 3, fill_u32);
        }
        dl->Flags = saved_flags;
    }
    if (!cfg.silhouette_outline) return;
    const float thickness = clampf(cfg.silhouette_outline_thickness, 1.0f, 10.0f);
    const int layers = std::clamp(static_cast<int>(std::lround(cfg.silhouette_outline_layers)),
                                  1, 16);
    const float strength = clamp01(cfg.silhouette_outline_strength / 1.5f);
    const Color base = cfg.silhouette_outline_color;
    const int count = static_cast<int>(poly.size());
    for (int layer = layers; layer >= 1; --layer) {
        const float t = static_cast<float>(layer) / static_cast<float>(layers + 1);
        const float width = thickness + t * thickness * 2.6f;
        const float a = clamp01(strength * 0.26f * (1.0f - t) * (1.0f - t) + 0.03f) * dim;
        dl->AddPolyline(poly.data(), count, to_u32(with_alpha(base, base.a * a)),
                        ImDrawFlags_Closed, width);
    }
    dl->AddPolyline(poly.data(), count, to_u32(with_alpha(base, base.a * dim)),
                    ImDrawFlags_Closed, thickness);
}

void draw_box_esp(ImDrawList* dl, const Config& cfg, const BoxRect& box, bool teammate,
                  float alpha_mul) {
    if (!cfg.box_enabled) return;
    const Color base = teammate ? cfg.box_target_color : cfg.box_color;
    const Color col = scale_alpha(base, cfg.box_opacity * alpha_mul);
    if (col.a <= 0.002f) return;
    const ImVec2 mn{box.x, box.y};
    const ImVec2 mx{box.right(), box.bottom()};
    const float th = clampf(cfg.box_thickness, 0.5f, 8.0f);
    const float glow = cfg.box_glow_strength;

    if (cfg.box_style == static_cast<int>(BoxStyle::Full)) {
        draw_glow_rect(dl, cfg, mn, mx, to_u32(col), glow);
        dl->AddRect(mn, mx, to_u32(col), 0.0f, 0, th);
    } else {
        const float len = std::min(box.w, box.h) * 0.24f;
        const ImVec2 corners[8][2] = {
            {{box.x, box.y + len}, {box.x, box.y}},
            {{box.x, box.y}, {box.x + len, box.y}},
            {{box.right() - len, box.y}, {box.right(), box.y}},
            {{box.right(), box.y}, {box.right(), box.y + len}},
            {{box.x, box.bottom() - len}, {box.x, box.bottom()}},
            {{box.x, box.bottom()}, {box.x + len, box.bottom()}},
            {{box.right() - len, box.bottom()}, {box.right(), box.bottom()}},
            {{box.right(), box.bottom()}, {box.right(), box.bottom() - len}},
        };
        if (cfg.box_glow) {
            const Color gc = with_alpha(col, col.a * 0.16f * glow);
            for (const auto& c : corners) {
                dl->AddLine(c[0], c[1], to_u32(gc), th + 4.0f);
            }
        }
        for (const auto& c : corners) {
            dl->AddLine(c[0], c[1], to_u32(col), th);
        }
    }
}

void draw_skeleton_esp(ImDrawList* dl, const Config& cfg,
                       const std::array<ImVec2, kMaxBones>& screen,
                       const std::array<bool, kMaxBones>& valid, bool teammate,
                       float alpha_mul) {
    if (!cfg.skeleton_enabled) return;
    const Color base = teammate ? cfg.skeleton_team_color : cfg.skeleton_enemy_color;
    const Color col = with_alpha(base, base.a * cfg.skeleton_opacity * alpha_mul);
    if (col.a <= 0.002f) return;
    const float th = clampf(cfg.skeleton_thickness, 0.5f, 8.0f);
    for (const BoneLink& link : kSkeletonLinks) {
        if (link.a < 0 || link.a >= kMaxBones || link.b < 0 || link.b >= kMaxBones) continue;
        const std::size_t ia = static_cast<std::size_t>(link.a);
        const std::size_t ib = static_cast<std::size_t>(link.b);
        if (!valid[ia] || !valid[ib]) continue;
        dl->AddLine(screen[ia], screen[ib], to_u32(with_alpha(col, col.a * 0.28f)),
                    th + 2.5f);
        dl->AddLine(screen[ia], screen[ib], to_u32(col), th);
    }
    if (cfg.skeleton_joints) {
        const float r = clampf(cfg.skeleton_joint_size, 1.0f, 8.0f);
        for (int i = 0; i < kMaxBones; ++i) {
            const std::size_t idx = static_cast<std::size_t>(i);
            if (!valid[idx]) continue;
            dl->AddCircleFilled(screen[idx], r, to_u32(with_alpha(col, col.a * 0.95f)), 12);
            dl->AddCircle(screen[idx], r + 1.2f, to_u32(with_alpha(col, col.a * 0.25f)), 12,
                          1.0f);
        }
    }
}

float draw_health_esp(ImDrawList* dl, ImFont* font, const Config& cfg, const BoxRect& box,
                      int health, float alpha_mul) {
    if (!cfg.health_enabled) return 0.0f;
    const float thick = clampf(cfg.health_width, 1.0f, 20.0f);
    const float gap = 6.0f;
    float bx = box.x, by = 0.0f, bw = box.w, bh = thick;
    switch (static_cast<HealthPosition>(cfg.health_position)) {
        case HealthPosition::Bottom:
            bx = box.x;
            by = box.bottom() + gap;
            bw = box.w;
            bh = thick;
            break;
        case HealthPosition::Top:
            bx = box.x;
            by = box.y - gap - thick;
            bw = box.w;
            bh = thick;
            break;
        case HealthPosition::Left:
            bx = box.x - gap - thick;
            by = box.y;
            bw = thick;
            bh = box.h;
            break;
        case HealthPosition::Right:
            bx = box.right() + gap;
            by = box.y;
            bw = thick;
            bh = box.h;
            break;
    }
    const float frac = clamp01(static_cast<float>(health) / 100.0f);
    Color hc = cfg.health_color_mode == static_cast<int>(HealthColorMode::Static)
                   ? cfg.health_color
                   : health_gradient_color(frac, 1.0f);
    hc = scale_alpha(hc, cfg.health_opacity * alpha_mul);
    const float rounding = std::min(bw, bh) * 0.35f;
    const ImVec2 bg_min{bx - 1.0f, by - 1.0f};
    const ImVec2 bg_max{bx + bw + 1.0f, by + bh + 1.0f};
    dl->AddRectFilled(bg_min, bg_max, IM_COL32(8, 4, 6, static_cast<int>(190 * alpha_mul)),
                      rounding + 1.0f);
    dl->AddRect(bg_min, bg_max, IM_COL32(70, 18, 28, static_cast<int>(220 * alpha_mul)),
                rounding + 1.0f, 0, 1.0f);

    const int hp = cfg.health_position;
    const bool horizontal = hp == static_cast<int>(HealthPosition::Bottom) ||
                            hp == static_cast<int>(HealthPosition::Top);
    ImVec2 fmin, fmax;
    if (horizontal) {
        fmin = ImVec2{bx, by};
        fmax = ImVec2{bx + std::max(4.0f, bw * frac), by + bh};
    } else {
        fmin = ImVec2{bx, by + bh * (1.0f - frac)};
        fmax = ImVec2{bx + bw, by + bh};
    }
    // Soft neon glow around the filled part.
    if (hc.a > 0.01f) {
        for (int i = 3; i >= 1; --i) {
            const float e = static_cast<float>(i) * 1.3f;
            dl->AddRect(ImVec2{fmin.x - e, fmin.y - e}, ImVec2{fmax.x + e, fmax.y + e},
                        to_u32(with_alpha(hc, hc.a * 0.14f)), rounding, 0, 1.6f);
        }
        dl->AddRectFilled(fmin, fmax, to_u32(hc), rounding);
        const Color hi = mix_color(hc, Color{1.0f, 1.0f, 1.0f, hc.a}, 0.35f);
        if (horizontal && bh >= 3.0f) {
            dl->AddRectFilled(ImVec2{fmin.x + 1.0f, fmin.y + 0.8f},
                              ImVec2{std::max(fmin.x + 1.0f, fmax.x - 1.0f), fmin.y + bh * 0.4f},
                              to_u32(with_alpha(hi, hi.a * 0.35f)), rounding * 0.5f);
        }
    }
    if (cfg.health_show_number) {
        const std::string num = std::to_string(std::clamp(health, 0, 100));
        const float fs = clampf(thick + 7.0f, 10.0f, 15.0f);
        const ImVec2 ts = text_size(font, fs, num);
        const ImVec2 tp{bx + (bw - ts.x) * 0.5f, by + (bh - ts.y) * 0.5f};
        const Color tc{1.0f, 0.96f, 0.96f, alpha_mul};
        draw_text_styled(dl, font, tp, fs, num, tc, true, true, 1.0f, 0.9f);
    }
    return thick + gap;
}

void draw_name_esp(ImDrawList* dl, ImFont* font, const Config& cfg, const BoxRect& box,
                  const std::string& name, float alpha_mul) {
    if (!cfg.name_enabled || name.empty()) return;
    const float fs = std::max(8.0f, cfg.name_size);
    const ImVec2 ts = text_size(font, fs, name);
    const ImVec2 pos{box.x + (box.w - ts.x) * 0.5f, box.y - ts.y - 4.0f};
    Color col = scale_alpha(cfg.name_color, cfg.name_opacity * alpha_mul);
    draw_text_styled(dl, font, pos, fs, name, col, cfg.name_shadow, cfg.name_outline,
                     cfg.name_outline_thickness, cfg.name_shadow_opacity);
}

float draw_weapon_esp(ImDrawList* dl, ImFont* font, const Config& cfg, const BoxRect& box,
                      const std::string& name, WeaponClass cls, float start_y,
                      float alpha_mul) {
    if (!cfg.weapon_enabled) return 0.0f;
    Color col = scale_alpha(cfg.weapon_color, cfg.weapon_opacity * alpha_mul);
    const float fs = std::max(8.0f, cfg.weapon_size);
    if (cfg.weapon_mode == static_cast<int>(WeaponMode::Icon)) {
        const float icon_h = fs + 2.0f;
        draw_weapon_icon(dl, box.x + box.w * 0.5f, start_y, fs, cls, col, cfg.weapon_shadow);
        return icon_h;
    }
    if (name.empty()) return 0.0f;
    const ImVec2 ts = text_size(font, fs, name);
    const ImVec2 pos{box.x + (box.w - ts.x) * 0.5f, start_y};
    draw_text_styled(dl, font, pos, fs, name, col, cfg.weapon_shadow, true, 1.0f, 0.85f);
    return ts.y;
}

float draw_distance_esp(ImDrawList* dl, ImFont* font, const Config& cfg, const BoxRect& box,
                        float distance_m, float start_y, float alpha_mul) {
    if (!cfg.distance_enabled) return 0.0f;
    char buf[48];
    if (cfg.distance_format == static_cast<int>(DistanceFormat::Feet)) {
        std::snprintf(buf, sizeof(buf), "%.0f ft",
                      static_cast<double>(distance_m * 3.2808399f));
    } else {
        std::snprintf(buf, sizeof(buf), "%.0f m", static_cast<double>(distance_m));
    }
    const float fs = std::max(8.0f, cfg.distance_size);
    const ImVec2 ts = text_size(font, fs, buf);
    const ImVec2 pos{box.x + (box.w - ts.x) * 0.5f, start_y};
    Color col = scale_alpha(cfg.distance_color, cfg.distance_opacity * alpha_mul);
    draw_text_styled(dl, font, pos, fs, buf, col, cfg.distance_shadow, true, 1.0f, 0.85f);
    return ts.y;
}

// ---------------------------------------------------------------------------
// X3D compact settings UI: custom neon widgets
// ---------------------------------------------------------------------------
const Color kUiAccentFallback{1.0f, 0.102f, 0.235f, 1.0f}; // #FF1A3C

struct UiStyle {
    Color accent;
    Color accent_hover;
    Color accent_muted;
    Color text{0.910f, 0.910f, 0.933f, 1.0f};      // #E8E8EE
    Color text_secondary{0.478f, 0.478f, 0.533f, 1.0f}; // #7A7A88
    Color text_disabled{0.243f, 0.243f, 0.290f, 1.0f};  // #3E3E4A
    Color card_bg{0.055f, 0.055f, 0.075f, 0.94f};  // ~#0E0E13
    Color card_hover{0.086f, 0.047f, 0.063f, 0.96f};
    Color card_border{0.133f, 0.133f, 0.169f, 1.0f}; // #22222B
    Color sep{0.102f, 0.102f, 0.133f, 1.0f};       // #1A1A22
    Color black{0.020f, 0.020f, 0.027f, 1.0f};
};

UiStyle make_ui_style(const Config& cfg) {
    UiStyle s;
    s.accent = cfg.accent_color;
    if (s.accent.a <= 0.01f) s.accent = kUiAccentFallback;
    s.accent.a = 1.0f;
    s.accent_hover = Color{clamp01(s.accent.r * 0.72f + 0.28f),
                           clamp01(s.accent.g * 0.55f + 0.22f),
                           clamp01(s.accent.b * 0.55f + 0.26f), 1.0f};
    s.accent_muted = Color{clamp01(s.accent.r * 0.55f), clamp01(s.accent.g * 0.35f + 0.02f),
                           clamp01(s.accent.b * 0.45f + 0.02f), 1.0f};
    return s;
}

Color ui_tint(const Color& c, bool dim) {
    if (!dim) return c;
    const Color grey{0.30f + c.r * 0.20f, 0.19f + c.g * 0.14f, 0.21f + c.b * 0.16f,
                     c.a * 0.82f};
    return grey;
}

void ui_glow_rect(ImDrawList* dl, const ImVec2& a, const ImVec2& b, float rounding,
                  const Color& color, float strength) {
    if (strength <= 0.01f) return;
    for (int i = 3; i >= 1; --i) {
        const float e = static_cast<float>(i) * 1.8f;
        dl->AddRect(ImVec2{a.x - e, a.y - e}, ImVec2{b.x + e, b.y + e},
                    to_u32(with_alpha(color, color.a * 0.12f * strength)), rounding + e, 0,
                    2.0f);
    }
}

void ui_text(ImDrawList* dl, ImFont* font, const ImVec2& pos, float size, const Color& color,
             const std::string& text) {
    if (font == nullptr || text.empty()) return;
    dl->AddText(font, size, pos, to_u32(color), text.c_str());
}

void ui_text_clipped(ImDrawList* dl, ImFont* font, const ImVec2& pos, float max_width,
                     float size, const Color& color, const std::string& text) {
    if (font == nullptr || text.empty() || max_width <= 2.0f) return;
    if (text_size(font, size, text).x <= max_width) {
        ui_text(dl, font, pos, size, color, text);
        return;
    }
    std::string shown = text;
    while (shown.size() > 2 && text_size(font, size, shown + "..").x > max_width) {
        shown.pop_back();
    }
    shown += "..";
    ui_text(dl, font, pos, size, color, shown);
}

void draw_gear_icon(ImDrawList* dl, const ImVec2& center, float radius, float rotation,
                    const Color& color, float glow) {
    if (glow > 0.01f) {
        dl->AddCircleFilled(center, radius + 5.0f, to_u32(with_alpha(color, 0.10f * glow)), 20);
        dl->AddCircle(center, radius + 3.0f, to_u32(with_alpha(color, 0.30f * glow)), 20,
                      1.5f);
    }
    const float r_inner = radius * 0.58f;
    const float r_tooth_in = radius * 0.78f;
    const float r_tooth_out = radius * 1.20f;
    const ImU32 c = to_u32(color);
    for (int i = 0; i < 6; ++i) {
        const float ang = rotation + static_cast<float>(i) * (kPi * 2.0f / 6.0f);
        const float ca = std::cos(ang), sa = std::sin(ang);
        const ImVec2 a{center.x + ca * r_tooth_in, center.y + sa * r_tooth_in};
        const ImVec2 b{center.x + ca * r_tooth_out, center.y + sa * r_tooth_out};
        dl->AddLine(a, b, c, 2.4f);
    }
    dl->AddCircle(center, radius * 0.80f, c, 18, 2.0f);
    dl->AddCircleFilled(center, r_inner * 0.36f, c, 12);
}

// ---------------------------------------------------------------------------
// Color picker conversions and widget
// ---------------------------------------------------------------------------
void rgb_to_hsv(const Color& c, float& h, float& s, float& v) {
    const float r = clamp01(c.r), g = clamp01(c.g), b = clamp01(c.b);
    const float mx = std::max({r, g, b});
    const float mn = std::min({r, g, b});
    const float delta = mx - mn;
    v = mx;
    s = mx > 1e-6f ? delta / mx : 0.0f;
    if (delta <= 1e-6f) {
        h = 0.0f;
        return;
    }
    if (mx == r) {
        h = (g - b) / delta + (g < b ? 6.0f : 0.0f);
    } else if (mx == g) {
        h = (b - r) / delta + 2.0f;
    } else {
        h = (r - g) / delta + 4.0f;
    }
    h /= 6.0f;
    h = h - std::floor(h);
}

Color hsv_to_rgb(float h, float s, float v, float a) {
    h = h - std::floor(h);
    s = clamp01(s);
    v = clamp01(v);
    const float h6 = h * 6.0f;
    const int sector = static_cast<int>(std::floor(h6)) % 6;
    const float f = h6 - std::floor(h6);
    const float p = v * (1.0f - s);
    const float q = v * (1.0f - f * s);
    const float t = v * (1.0f - (1.0f - f) * s);
    switch (sector) {
        case 0: return Color{v, t, p, a};
        case 1: return Color{q, v, p, a};
        case 2: return Color{p, v, t, a};
        case 3: return Color{p, q, v, a};
        case 4: return Color{t, p, v, a};
        default: return Color{v, p, q, a};
    }
}

struct SettingSpec {
    enum class Kind { Checkbox, Slider, Combo, Color };
    Kind kind = Kind::Checkbox;
    const char* label = "";
    bool* b = nullptr;
    float* f = nullptr;
    float minv = 0.0f;
    float maxv = 1.0f;
    float step = 0.0f;
    const char* fmt = "%.2f";
    int* i = nullptr;
    const char* const* items = nullptr;
    int item_count = 0;
    Color* color = nullptr;
};

SettingSpec make_cb(const char* label, bool* b) {
    SettingSpec s;
    s.kind = SettingSpec::Kind::Checkbox;
    s.label = label;
    s.b = b;
    return s;
}
SettingSpec make_slider(const char* label, float* f, float mn, float mx, const char* fmt,
                        float step = 0.0f) {
    SettingSpec s;
    s.kind = SettingSpec::Kind::Slider;
    s.label = label;
    s.f = f;
    s.minv = mn;
    s.maxv = mx;
    s.fmt = fmt;
    s.step = step;
    return s;
}
SettingSpec make_combo(const char* label, int* i, const char* const* items, int count) {
    SettingSpec s;
    s.kind = SettingSpec::Kind::Combo;
    s.label = label;
    s.i = i;
    s.items = items;
    s.item_count = count;
    return s;
}
SettingSpec make_color(const char* label, Color* c) {
    SettingSpec s;
    s.kind = SettingSpec::Kind::Color;
    s.label = label;
    s.color = c;
    return s;
}

float setting_height(const SettingSpec&) { return 29.0f; }

const char* const kBoxStyleNames[] = {"Full", "Corner"};
const char* const kHealthPosNames[] = {"Bottom", "Top", "Left", "Right"};
const char* const kHealthModeNames[] = {"Gradient", "Static"};
const char* const kWeaponModeNames[] = {"Icon", "Text"};
const char* const kDistanceFormatNames[] = {"Meters (m)", "Feet (ft)"};

void build_group_specs(GroupId id, Config& c, std::vector<SettingSpec>& out) {
    out.clear();
    switch (id) {
        case GroupId::General:
            out.push_back(make_cb("Team check", &c.team_check));
            out.push_back(make_cb("Visible check", &c.visible_check));
            out.push_back(make_cb("Dormant check", &c.dormant_check));
            out.push_back(make_cb("Ignore dead", &c.ignore_dead));
            out.push_back(make_slider("Max distance", &c.max_distance, 10.0f, 2000.0f, "%.0f m",
                                      10.0f));
            out.push_back(make_cb("Stream-proof mode", &c.stream_proof));
            out.push_back(make_slider("Invisible opacity", &c.invisible_opacity, 0.0f, 1.0f,
                                      "%.2f", 0.05f));
            out.push_back(make_color("UI accent", &c.accent_color));
            break;
        case GroupId::Box:
            out.push_back(make_cb("Enabled", &c.box_enabled));
            out.push_back(make_combo("Style", &c.box_style,
                                     kBoxStyleNames, 2));
            out.push_back(make_slider("Thickness", &c.box_thickness, 0.5f, 5.0f, "%.1f px",
                                      0.1f));
            out.push_back(make_cb("Glow", &c.box_glow));
            out.push_back(make_slider("Glow strength", &c.box_glow_strength, 0.0f, 2.0f, "%.2f",
                                      0.05f));
            out.push_back(make_color("Enemy color", &c.box_color));
            out.push_back(make_color("Target color", &c.box_target_color));
            out.push_back(make_slider("Opacity", &c.box_opacity, 0.0f, 1.0f, "%.2f", 0.05f));
            break;
        case GroupId::Silhouette:
            out.push_back(make_cb("Enabled", &c.silhouette_enabled));
            out.push_back(make_color("Enemy fill", &c.silhouette_enemy_color));
            out.push_back(make_slider("Enemy alpha", &c.silhouette_enemy_alpha, 0.1f, 0.9f,
                                      "%.2f", 0.05f));
            out.push_back(make_color("Team fill", &c.silhouette_team_color));
            out.push_back(make_slider("Team alpha", &c.silhouette_team_alpha, 0.1f, 0.9f,
                                      "%.2f", 0.05f));
            out.push_back(make_cb("Neon outline", &c.silhouette_outline));
            out.push_back(make_slider("Outline width", &c.silhouette_outline_thickness, 1.0f,
                                      8.0f, "%.1f px", 0.5f));
            out.push_back(make_slider("Glow layers", &c.silhouette_outline_layers, 1.0f, 16.0f,
                                      "%.0f", 1.0f));
            out.push_back(make_color("Outline color", &c.silhouette_outline_color));
            out.push_back(make_slider("Outline glow", &c.silhouette_outline_strength, 0.0f,
                                      1.5f, "%.2f", 0.05f));
            break;
        case GroupId::Health:
            out.push_back(make_combo("Position", &c.health_position,
                                     kHealthPosNames, 4));
            out.push_back(make_slider("Width", &c.health_width, 2.0f, 10.0f, "%.1f px", 0.5f));
            out.push_back(make_cb("Show number", &c.health_show_number));
            out.push_back(make_combo("Color scheme", &c.health_color_mode,
                                     kHealthModeNames, 2));
            out.push_back(make_color("Static color", &c.health_color));
            out.push_back(make_slider("Opacity", &c.health_opacity, 0.0f, 1.0f, "%.2f", 0.05f));
            break;
        case GroupId::Name:
            out.push_back(make_slider("Size", &c.name_size, 8.0f, 28.0f, "%.0f px", 1.0f));
            out.push_back(make_color("Color", &c.name_color));
            out.push_back(make_slider("Opacity", &c.name_opacity, 0.0f, 1.0f, "%.2f", 0.05f));
            out.push_back(make_cb("Shadow", &c.name_shadow));
            out.push_back(make_cb("Outline", &c.name_outline));
            out.push_back(make_slider("Outline width", &c.name_outline_thickness, 0.5f, 3.0f,
                                      "%.1f px", 0.1f));
            break;
        case GroupId::Weapon:
            out.push_back(make_combo("Mode", &c.weapon_mode,
                                     kWeaponModeNames, 2));
            out.push_back(make_slider("Size", &c.weapon_size, 8.0f, 28.0f, "%.0f px", 1.0f));
            out.push_back(make_color("Color", &c.weapon_color));
            out.push_back(make_slider("Opacity", &c.weapon_opacity, 0.0f, 1.0f, "%.2f", 0.05f));
            out.push_back(make_cb("Shadow", &c.weapon_shadow));
            break;
        case GroupId::Distance:
            out.push_back(make_combo("Format", &c.distance_format,
                                     kDistanceFormatNames, 2));
            out.push_back(make_slider("Size", &c.distance_size, 8.0f, 22.0f, "%.0f px", 1.0f));
            out.push_back(make_color("Color", &c.distance_color));
            out.push_back(make_slider("Opacity", &c.distance_opacity, 0.0f, 1.0f, "%.2f",
                                      0.05f));
            out.push_back(make_cb("Shadow", &c.distance_shadow));
            break;
        case GroupId::Skeleton:
            out.push_back(make_slider("Thickness", &c.skeleton_thickness, 1.0f, 5.0f,
                                      "%.1f px", 0.1f));
            out.push_back(make_color("Enemy color", &c.skeleton_enemy_color));
            out.push_back(make_color("Team color", &c.skeleton_team_color));
            out.push_back(make_slider("Opacity", &c.skeleton_opacity, 0.0f, 1.0f, "%.2f",
                                      0.05f));
            out.push_back(make_cb("Joints", &c.skeleton_joints));
            out.push_back(make_slider("Joint size", &c.skeleton_joint_size, 1.0f, 5.0f,
                                      "%.1f px", 0.1f));
            break;
        default:
            break;
    }
}

const char* const kGroupTitles[] = {"GENERAL", "BOX", "SILHOUETTE", "HEALTH",
                                    "NAME", "WEAPON", "DISTANCE", "SKELETON"};

// ---------------------------------------------------------------------------
// Custom widget drawing (dark neon red/black X3D style)
// ---------------------------------------------------------------------------
void draw_setting_checkbox(const UiStyle& st, ImDrawList* dl, ImFont* font, SettingSpec& spec,
                           float x, float y, float w, float h, bool dim) {
    ImGui::SetCursorScreenPos(ImVec2{x, y});
    const bool clicked = ImGui::InvisibleButton("##cb", ImVec2{w, h - 2.0f});
    const bool hovered = ImGui::IsItemHovered();
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (hovered) {
        dl->AddRectFilled(ImVec2{x, y + 1.0f}, ImVec2{x + w, y + h - 3.0f},
                          to_u32(with_alpha(st.accent, 0.05f)), 4.0f);
    }
    if (clicked) *spec.b = !*spec.b;
    const bool on = *spec.b;
    const float s = 14.0f;
    const ImVec2 bmin{x + 2.0f, y + (h - s) * 0.5f};
    const ImVec2 bmax{bmin.x + s, bmin.y + s};
    if (on) {
        ui_glow_rect(dl, bmin, bmax, 3.0f, dim ? ui_tint(st.accent, true) : st.accent,
                     0.8f);
        dl->AddRectFilled(bmin, bmax, to_u32(ui_tint(st.accent, dim)), 3.0f);
        dl->AddRect(bmin, bmax, to_u32(ui_tint(st.accent_hover, dim)), 3.0f, 0, 1.4f);
        const ImU32 tick = to_u32(with_alpha(st.black, dim ? 0.6f : 1.0f));
        dl->AddLine(ImVec2{bmin.x + 3.2f, bmin.y + 7.0f}, ImVec2{bmin.x + 5.8f, bmin.y + 9.8f},
                    tick, 2.0f);
        dl->AddLine(ImVec2{bmin.x + 5.8f, bmin.y + 9.8f}, ImVec2{bmin.x + 11.0f, bmin.y + 3.8f},
                    tick, 2.0f);
    } else {
        dl->AddRectFilled(bmin, bmax, to_u32(Color{0.055f, 0.043f, 0.055f, 0.95f}), 3.0f);
        dl->AddRect(bmin, bmax,
                    to_u32(hovered ? (dim ? st.text_secondary : st.accent)
                                   : (dim ? st.text_disabled : st.accent_muted)),
                    3.0f, 0, 1.2f);
    }
    const Color tc = dim ? ui_tint(st.text_secondary, true)
                         : (on ? st.text : st.text_secondary);
    ui_text_clipped(dl, font, ImVec2{bmin.x + 23.0f, y + (h - 15.0f) * 0.5f - 1.0f},
                    w - 28.0f, 12.5f, tc, spec.label);
}

void draw_setting_slider(const UiStyle& st, ImDrawList* dl, ImFont* font, SettingSpec& spec,
                         float x, float y, float w, float h, bool dim) {
    const float label_w = std::min(150.0f, w * 0.42f);
    const float val_w = 62.0f;
    const float track_x = x + label_w + 8.0f;
    const float track_w = std::max(30.0f, w - label_w - val_w - 16.0f);
    const float cy = y + h * 0.5f;
    ui_text_clipped(dl, font, ImVec2{x + 2.0f, cy - 8.5f}, label_w - 6.0f, 12.5f,
                    dim ? ui_tint(st.text_secondary, true) : st.text_secondary, spec.label);
    ImGui::SetCursorScreenPos(ImVec2{track_x, y + 3.0f});
    ImGui::InvisibleButton("##sl", ImVec2{track_w, h - 6.0f});
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    if (hovered || active) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    float value = clampf(*spec.f, spec.minv, spec.maxv);
    if (active && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        const float frac = clamp01((ImGui::GetIO().MousePos.x - track_x) / track_w);
        value = spec.minv + frac * (spec.maxv - spec.minv);
        if (spec.step > 0.0001f) {
            value = std::round((value - spec.minv) / spec.step) * spec.step + spec.minv;
        }
        *spec.f = clampf(value, spec.minv, spec.maxv);
        value = *spec.f;
    }
    const float frac = clamp01((value - spec.minv) / std::max(1e-5f, spec.maxv - spec.minv));
    const ImVec2 tmin{track_x, cy - 3.5f};
    const ImVec2 tmax{track_x + track_w, cy + 3.5f};
    dl->AddRectFilled(tmin, tmax, to_u32(Color{0.102f, 0.055f, 0.070f, 0.98f}), 3.5f);
    dl->AddRect(tmin, tmax, to_u32(with_alpha(dim ? st.text_disabled : st.accent_muted, 0.65f)),
                3.5f, 0, 1.0f);
    const ImVec2 fmax{track_x + std::max(4.0f, track_w * frac), cy + 3.5f};
    const Color fill_c = dim ? ui_tint(st.accent_muted, true) : st.accent;
    if (frac > 0.002f) {
        dl->AddRectFilled(tmin, fmax, to_u32(with_alpha(fill_c, 0.92f)), 3.5f);
    }
    const ImVec2 knob{track_x + track_w * frac, cy};
    const float hov = (hovered || active) ? 1.0f : 0.0f;
    if (!dim) {
        for (int i = 3; i >= 1; --i) {
            dl->AddCircle(knob, 5.0f + static_cast<float>(i) * 1.7f,
                          to_u32(with_alpha(st.accent, (0.10f + 0.04f * hov) * 0.6f)), 0,
                          2.0f);
        }
    }
    dl->AddCircleFilled(knob, 5.5f, to_u32(dim ? ui_tint(st.accent_muted, true)
                                                : (hov > 0.5f ? st.accent_hover : st.accent)),
                        18);
    dl->AddCircle(knob, 5.5f, to_u32(with_alpha(dim ? st.text_disabled : st.accent_hover, 0.95f)),
                  18, 1.4f);
    dl->AddCircleFilled(knob, 2.0f, to_u32(Color{1.0f, 0.90f, 0.92f, 0.95f}), 12);

    const ImVec2 vmin{x + w - val_w, cy - 10.0f};
    const ImVec2 vmax{x + w, cy + 10.0f};
    dl->AddRectFilled(vmin, vmax, to_u32(Color{0.035f, 0.027f, 0.037f, 0.96f}), 4.0f);
    dl->AddRect(vmin, vmax, to_u32(dim ? st.text_disabled : st.accent_muted), 4.0f, 0, 1.0f);
    char buf[48];
    std::snprintf(buf, sizeof(buf), spec.fmt, static_cast<double>(value));
    const ImVec2 ts = text_size(font, 11.5f, buf);
    ui_text(dl, font, ImVec2{vmin.x + (val_w - ts.x) * 0.5f, cy - ts.y * 0.5f}, 11.5f,
            dim ? ui_tint(st.text, true) : st.text, buf);
}

void draw_color_picker_content(const UiStyle& st, ImDrawList* dl, ImFont* font, Color& color) {
    const float width = 232.0f;
    float hue = 0.0f, sat = 0.0f, val = 0.0f;
    rgb_to_hsv(color, hue, sat, val);
    ImGuiStorage* storage = ImGui::GetStateStorage();
    const ImGuiID hue_key = ImGui::GetID("##hue_store");
    const ImGuiID hue_init_key = ImGui::GetID("##hue_init");
    if (!storage->GetBool(hue_init_key, false)) {
        storage->SetBool(hue_init_key, true);
        storage->SetFloat(hue_key, hue);
    } else {
        hue = storage->GetFloat(hue_key, hue);
    }

    // Saturation / value square.
    ImGui::InvisibleButton("##sv", ImVec2{width, 128.0f});
    const ImVec2 sv_min = ImGui::GetItemRectMin();
    const ImVec2 sv_max = ImGui::GetItemRectMax();
    if (ImGui::IsItemActive()) {
        const ImVec2 m = ImGui::GetIO().MousePos;
        sat = clamp01((m.x - sv_min.x) / width);
        val = 1.0f - clamp01((m.y - sv_min.y) / 128.0f);
        color = hsv_to_rgb(hue, sat, val, color.a);
    }
    {
        const Color hue_f = hsv_to_rgb(hue, 1.0f, 1.0f, 1.0f);
        dl->AddRectFilledMultiColor(sv_min, sv_max, IM_COL32_WHITE, to_u32(hue_f),
                                    to_u32(hue_f), IM_COL32_WHITE);
        dl->AddRectFilledMultiColor(sv_min, sv_max, IM_COL32(0, 0, 0, 0),
                                    IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 255),
                                    IM_COL32(0, 0, 0, 255));
        dl->AddRect(sv_min, sv_max, to_u32(st.accent_muted), 0.0f, 0, 1.0f);
        const ImVec2 marker{sv_min.x + sat * width, sv_min.y + (1.0f - val) * 128.0f};
        dl->AddCircle(marker, 6.5f, IM_COL32(0, 0, 0, 200), 16, 2.5f);
        dl->AddCircle(marker, 5.0f, IM_COL32_WHITE, 16, 1.8f);
    }

    ImGui::Dummy(ImVec2{width, 5.0f});

    // Hue bar.
    {
        ImGui::InvisibleButton("##huebar", ImVec2{width, 12.0f});
        const ImVec2 h_min = ImGui::GetItemRectMin();
        const ImVec2 h_max = ImGui::GetItemRectMax();
        if (ImGui::IsItemActive() || (ImGui::IsItemClicked() && !ImGui::IsItemActive())) {
            hue = clamp01((ImGui::GetIO().MousePos.x - h_min.x) / width);
            storage->SetFloat(hue_key, hue);
            color = hsv_to_rgb(hue, sat, val, color.a);
        }
        const int segs = 36;
        for (int i = 0; i < segs; ++i) {
            const float x0 = h_min.x + width * static_cast<float>(i) / segs;
            const float x1 = h_min.x + width * static_cast<float>(i + 1) / segs + 0.5f;
            const Color c = hsv_to_rgb((static_cast<float>(i) + 0.5f) / segs, 1.0f, 1.0f, 1.0f);
            dl->AddRectFilled(ImVec2{x0, h_min.y}, ImVec2{x1, h_max.y}, to_u32(c));
        }
        dl->AddRect(h_min, h_max, to_u32(st.accent_muted), 0.0f, 0, 1.0f);
        const float hx = h_min.x + hue * width;
        dl->AddLine(ImVec2{hx, h_min.y - 2.0f}, ImVec2{hx, h_max.y + 2.0f},
                    IM_COL32(255, 255, 255, 240), 2.0f);
    }

    ImGui::Dummy(ImVec2{width, 5.0f});

    // Alpha bar.
    {
        ImGui::InvisibleButton("##alphabar", ImVec2{width, 12.0f});
        const ImVec2 a_min = ImGui::GetItemRectMin();
        const ImVec2 a_max = ImGui::GetItemRectMax();
        if (ImGui::IsItemActive()) {
            color.a = clamp01((ImGui::GetIO().MousePos.x - a_min.x) / width);
        }
        dl->AddRectFilled(a_min, a_max, IM_COL32(24, 12, 16, 255));
        const Color c0 = with_alpha(Color{color.r, color.g, color.b, 1.0f}, 0.0f);
        const Color c1 = with_alpha(Color{color.r, color.g, color.b, 1.0f}, 1.0f);
        dl->AddRectFilledMultiColor(a_min, a_max, to_u32(c0), to_u32(c1), to_u32(c1),
                                    to_u32(c0));
        dl->AddRect(a_min, a_max, to_u32(st.accent_muted), 0.0f, 0, 1.0f);
        const float ax = a_min.x + clamp01(color.a) * width;
        dl->AddLine(ImVec2{ax, a_min.y - 2.0f}, ImVec2{ax, a_max.y + 2.0f},
                    IM_COL32(255, 255, 255, 240), 2.0f);
    }

    ImGui::Dummy(ImVec2{width, 18.0f});
    const ImVec2 hp = ImGui::GetCursorScreenPos();
    const std::string hex = color_to_hex(color);
    ui_text(dl, font, ImVec2{hp.x, hp.y - 17.0f}, 11.5f, st.text, hex);
}

void draw_combo_popup_style(const UiStyle& st) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{6.0f, 6.0f});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2{0.0f, 2.0f});
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 5.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, to_u32(Color{0.027f, 0.027f, 0.037f, 0.99f}));
    ImGui::PushStyleColor(ImGuiCol_Border, to_u32(st.accent_muted));
    ImGui::PushStyleColor(ImGuiCol_Header, to_u32(with_alpha(st.accent_muted, 0.45f)));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, to_u32(with_alpha(st.accent, 0.55f)));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, to_u32(with_alpha(st.accent, 0.75f)));
    ImGui::PushStyleColor(ImGuiCol_Text, to_u32(st.text));
}

void draw_combo_popup_style_pop() {
    ImGui::PopStyleColor(6);
    ImGui::PopStyleVar(3);
}

void draw_setting_combo(const UiStyle& st, ImDrawList* dl, ImFont* font, SettingSpec& spec,
                        float x, float y, float w, float h, bool dim) {
    const float btn_w = std::min(176.0f, w * 0.48f);
    const float cy = y + h * 0.5f;
    ui_text_clipped(dl, font, ImVec2{x + 2.0f, cy - 8.5f}, w - btn_w - 12.0f, 12.5f,
                    dim ? ui_tint(st.text_secondary, true) : st.text_secondary, spec.label);
    const ImVec2 bmin{x + w - btn_w, cy - 11.0f};
    const ImVec2 bmax{x + w, cy + 11.0f};
    ImGui::SetCursorScreenPos(bmin);
    const bool clicked = ImGui::InvisibleButton("##combo", ImVec2{btn_w, 22.0f});
    const bool hovered = ImGui::IsItemHovered();
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (clicked) ImGui::OpenPopup("##combo_popup");
    dl->AddRectFilled(bmin, bmax,
                      to_u32(mix_color(Color{0.043f, 0.035f, 0.047f, 1.0f},
                                       Color{0.11f, 0.035f, 0.055f, 1.0f},
                                       hovered ? 0.8f : 0.0f)),
                      4.0f);
    dl->AddRect(bmin, bmax,
                to_u32(hovered ? (dim ? st.text_secondary : st.accent_hover)
                               : (dim ? st.text_disabled : st.accent_muted)),
                4.0f, 0, 1.0f);
    const int idx = spec.i != nullptr
                        ? std::clamp(*spec.i, 0, std::max(0, spec.item_count - 1))
                        : 0;
    const char* cur = (spec.items != nullptr && spec.item_count > 0) ? spec.items[idx] : "";
    ui_text_clipped(dl, font, ImVec2{bmin.x + 9.0f, cy - 8.5f}, btn_w - 34.0f, 12.0f,
                    dim ? ui_tint(st.text, true) : st.text, cur);
    const ImVec2 arr{bmax.x - 13.0f, cy};
    dl->AddTriangleFilled(ImVec2{arr.x - 4.0f, arr.y - 2.0f}, ImVec2{arr.x + 4.0f, arr.y - 2.0f},
                          ImVec2{arr.x, arr.y + 3.5f},
                          to_u32(dim ? st.text_secondary : st.accent_hover));

    draw_combo_popup_style(st);
    if (ImGui::BeginPopup("##combo_popup")) {
        for (int i = 0; i < spec.item_count; ++i) {
            const bool selected = i == idx;
            ImGui::PushID(i);
            if (ImGui::Selectable(spec.items[i], selected, 0, ImVec2{btn_w - 12.0f, 23.0f})) {
                *spec.i = i;
                ImGui::CloseCurrentPopup();
            }
            if (selected) {
                const ImVec2 rmin = ImGui::GetItemRectMin();
                const ImVec2 rmax = ImGui::GetItemRectMax();
                ImGui::GetWindowDrawList()->AddRectFilled(
                    ImVec2{rmin.x, rmin.y + 4.0f}, ImVec2{rmin.x + 2.0f, rmax.y - 4.0f},
                    to_u32(st.accent));
            }
            ImGui::PopID();
        }
        ImGui::EndPopup();
    }
    draw_combo_popup_style_pop();
}

void draw_setting_color(const UiStyle& st, ImDrawList* dl, ImFont* font, SettingSpec& spec,
                        float x, float y, float w, float h, bool dim) {
    const float btn_w = std::min(140.0f, w * 0.44f);
    const float cy = y + h * 0.5f;
    ui_text_clipped(dl, font, ImVec2{x + 2.0f, cy - 8.5f}, w - btn_w - 12.0f, 12.5f,
                    dim ? ui_tint(st.text_secondary, true) : st.text_secondary, spec.label);
    const ImVec2 bmin{x + w - btn_w, cy - 11.0f};
    const ImVec2 bmax{x + w, cy + 11.0f};
    ImGui::SetCursorScreenPos(bmin);
    const bool clicked = ImGui::InvisibleButton("##color", ImVec2{btn_w, 22.0f});
    const bool hovered = ImGui::IsItemHovered();
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (clicked) ImGui::OpenPopup("##color_popup");
    dl->AddRectFilled(bmin, bmax, to_u32(Color{0.043f, 0.035f, 0.047f, 0.96f}), 4.0f);
    dl->AddRect(bmin, bmax,
                to_u32(hovered ? (dim ? st.text_secondary : st.accent_hover)
                               : (dim ? st.text_disabled : st.accent_muted)),
                4.0f, 0, 1.0f);
    const Color c = dim ? ui_tint(*spec.color, true) : *spec.color;
    const ImVec2 smin{bmin.x + 5.0f, bmin.y + 4.0f};
    const ImVec2 smax{smin.x + 24.0f, bmin.y + 18.0f};
    dl->AddRectFilled(ImVec2{smin.x - 1.0f, smin.y - 1.0f}, ImVec2{smax.x + 1.0f, smax.y + 1.0f},
                      IM_COL32(10, 6, 8, 255), 3.0f);
    dl->AddRectFilled(smin, smax, to_u32(with_alpha(Color{c.r, c.g, c.b, 1.0f}, c.a)), 2.0f);
    dl->AddRect(smin, smax, to_u32(with_alpha(st.accent_muted, 0.9f)), 2.0f, 0, 1.0f);
    const std::string hex = color_to_hex(*spec.color).substr(0, 7);
    ui_text(dl, font, ImVec2{smax.x + 7.0f, cy - 7.0f}, 11.0f,
            dim ? ui_tint(st.text, true) : st.text, hex);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{10.0f, 10.0f});
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 6.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, to_u32(Color{0.027f, 0.027f, 0.037f, 0.99f}));
    ImGui::PushStyleColor(ImGuiCol_Border, to_u32(st.accent_muted));
    if (ImGui::BeginPopup("##color_popup")) {
        draw_color_picker_content(st, ImGui::GetWindowDrawList(), font, *spec.color);
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
}

void draw_setting_spec(const UiStyle& st, ImDrawList* dl, ImFont* font, SettingSpec& spec,
                       float x, float y, float w, float h, bool dim) {
    switch (spec.kind) {
        case SettingSpec::Kind::Checkbox:
            draw_setting_checkbox(st, dl, font, spec, x, y, w, h, dim);
            break;
        case SettingSpec::Kind::Slider:
            draw_setting_slider(st, dl, font, spec, x, y, w, h, dim);
            break;
        case SettingSpec::Kind::Combo:
            draw_setting_combo(st, dl, font, spec, x, y, w, h, dim);
            break;
        case SettingSpec::Kind::Color:
            draw_setting_color(st, dl, font, spec, x, y, w, h, dim);
            break;
    }
}

bool ui_small_button(const UiStyle& st, ImDrawList* dl, ImFont* font, const char* id,
                     const char* label, float x, float y, float w, float h, bool primary) {
    ImGui::SetCursorScreenPos(ImVec2{x, y});
    const bool clicked = ImGui::InvisibleButton(id, ImVec2{w, h});
    const bool hovered = ImGui::IsItemHovered();
    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    const ImVec2 mn{x, y};
    const ImVec2 mx{x + w, y + h};
    const Color bg = primary
                         ? mix_color(st.accent_muted, st.accent, hovered ? 0.72f : 0.36f)
                         : mix_color(Color{0.055f, 0.047f, 0.062f, 0.96f},
                                     Color{0.12f, 0.045f, 0.065f, 0.98f}, hovered ? 1.0f : 0.0f);
    if (hovered && primary) ui_glow_rect(dl, mn, mx, 4.0f, st.accent, 0.8f);
    dl->AddRectFilled(mn, mx, to_u32(bg), 4.0f);
    dl->AddRect(mn, mx, to_u32(hovered ? st.accent_hover : st.accent_muted), 4.0f, 0, 1.0f);
    const ImVec2 ts = text_size(font, 11.0f, label);
    ui_text(dl, font, ImVec2{x + (w - ts.x) * 0.5f, y + (h - ts.y) * 0.5f}, 11.0f,
            hovered ? st.text : mix_color(st.text, st.accent_hover, 0.35f), label);
    return clicked;
}

} // namespace

// ---------------------------------------------------------------------------
// Esp implementation
// ---------------------------------------------------------------------------
struct Esp::Impl {
    struct GroupUi {
        float expand = 0.0f;
        float toggle = 0.0f;
        float gear_hover = 0.0f;
        bool init = false;
    };

    struct EntityState {
        float alpha = 0.0f;
        double last_seen = 0.0;
    };

    struct PlayerDraw {
        std::uintptr_t pawn = 0;
        bool teammate = false;
        int health = 100;
        float distance_m = 0.0f;
        std::string name;
        std::string weapon;
        WeaponClass weapon_class = WeaponClass::Generic;
        bool visible = true;
        bool on_screen = false;
        bool have_box = false;
        BoxRect box;
        ImVec2 head_screen{0.0f, 0.0f};
        ImVec2 feet_screen{0.0f, 0.0f};
        std::array<ImVec2, kMaxBones> bone_screen{};
        std::array<bool, kMaxBones> bone_valid{};
        std::vector<ImVec2> silhouette;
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
    std::array<GroupUi, kGroupCount> group_ui{};
    std::string status_message;
    double status_until = 0.0;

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

    // EntityList chunk indexing: chunk = list + 0x10 + 8 * ((idx & 0x7FFF) >> 9),
    // entry = chunk + 8 * (idx & 0x1FF).
    bool read_entity(std::uintptr_t list, int index, std::uintptr_t& out) const {
        if (!valid_ptr(list) || index <= 0 || index > 0x7FFF) return false;
        const std::uintptr_t chunk_slot =
            list + 0x10u + 8u * static_cast<std::uintptr_t>((index & 0x7FFF) >> 9);
        std::uintptr_t chunk = 0;
        if (!read_ptr(chunk_slot, chunk)) return false;
        const std::uintptr_t entry_slot =
            chunk + 8u * static_cast<std::uintptr_t>(index & 0x1FF);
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

    std::string read_weapon(std::uintptr_t pawn, std::uintptr_t list,
                            WeaponClass& out_class) const {
        out_class = WeaponClass::Generic;
        if (!valid_ptr(pawn) || !valid_ptr(list)) return std::string();
        std::uintptr_t services = 0;
        if (!read_ptr(pawn + cfg.offsets.m_pWeaponServices, services)) return std::string();
        std::uint32_t active_handle = 0;
        if (!read(services + cfg.offsets.m_hActiveWeapon, active_handle)) return std::string();
        const int weapon_index = static_cast<int>(active_handle & 0x7FFFu);
        if (weapon_index <= 0 || weapon_index == 0x7FFF) return std::string();
        std::uintptr_t weapon_entity = 0;
        if (!read_entity(list, weapon_index, weapon_entity)) return std::string();
        std::uint16_t def_index = 0;
        if (!read(weapon_entity + cfg.offsets.m_iItemDefinitionIndex, def_index)) {
            return std::string();
        }
        const WeaponInfo info = weapon_info_for(static_cast<int>(def_index));
        out_class = info.cls;
        return std::string(info.name);
    }

    bool read_bone_world(std::uintptr_t bone_array, int index, Vec3& out) const {
        if (!valid_ptr(bone_array) || index < 0 || index >= kMaxBones) return false;
        const std::uintptr_t address =
            bone_array + static_cast<std::uintptr_t>(index) * cfg.offsets.bone_stride;
        if (!read_vec3(address, out)) return false;
        // Reject unused all-zero bone slots.
        return std::fabs(out.x) + std::fabs(out.y) + std::fabs(out.z) > 1e-3f;
    }

    bool read_origin(std::uintptr_t pawn, Vec3& origin, std::uintptr_t& scene) const {
        if (!read_ptr(pawn + cfg.offsets.m_pGameSceneNode, scene)) return false;
        return read_vec3(scene + cfg.offsets.m_vecOrigin, origin);
    }

    void update_group_ui(float dt) {
        const float dt_c = clampf(dt, 0.0f, 0.1f);
        for (std::size_t i = 0; i < kGroupCount; ++i) {
            GroupUi& ui = group_ui[i];
            const bool* enabled = nullptr;
            switch (static_cast<GroupId>(i)) {
                case GroupId::General: enabled = &cfg.enabled; break;
                case GroupId::Box: enabled = &cfg.box_enabled; break;
                case GroupId::Silhouette: enabled = &cfg.silhouette_enabled; break;
                case GroupId::Health: enabled = &cfg.health_enabled; break;
                case GroupId::Name: enabled = &cfg.name_enabled; break;
                case GroupId::Weapon: enabled = &cfg.weapon_enabled; break;
                case GroupId::Distance: enabled = &cfg.distance_enabled; break;
                case GroupId::Skeleton: enabled = &cfg.skeleton_enabled; break;
                default: break;
            }
            if (!ui.init) {
                ui.toggle = (enabled != nullptr && *enabled) ? 1.0f : 0.0f;
                ui.expand = cfg.panel_open[i] ? 1.0f : 0.0f;
                ui.init = true;
            }
            const float target_t = (enabled != nullptr && *enabled) ? 1.0f : 0.0f;
            const float step_t = dt_c / 0.15f;
            if (ui.toggle < target_t) ui.toggle = std::min(target_t, ui.toggle + step_t);
            if (ui.toggle > target_t) ui.toggle = std::max(target_t, ui.toggle - step_t);
            const float target_e = cfg.panel_open[i] ? 1.0f : 0.0f;
            const float step_e = dt_c / 0.20f;
            if (ui.expand < target_e) ui.expand = std::min(target_e, ui.expand + step_e);
            if (ui.expand > target_e) ui.expand = std::max(target_e, ui.expand - step_e);
        }
    }

    void draw_player(ImDrawList* dl, ImFont* font, const PlayerDraw& p, float alpha_mul) {
        const float fade = clamp01(alpha_mul);
        if (fade <= 0.002f) return;
        if (cfg.silhouette_enabled) {
            draw_silhouette(dl, cfg, p.silhouette, p.teammate, fade);
        }
        if (cfg.skeleton_enabled) {
            draw_skeleton_esp(dl, cfg, p.bone_screen, p.bone_valid, p.teammate, fade);
        }
        if (cfg.box_enabled) {
            draw_box_esp(dl, cfg, p.box, p.teammate, fade);
        }
        if (cfg.health_enabled) {
            draw_health_esp(dl, font, cfg, p.box, p.health, fade);
        }
        if (cfg.name_enabled) {
            draw_name_esp(dl, font, cfg, p.box, p.name, fade);
        }
        float below_y = p.box.bottom() + 6.0f;
        if (cfg.health_enabled &&
            cfg.health_position == static_cast<int>(HealthPosition::Bottom)) {
            below_y += clampf(cfg.health_width, 1.0f, 20.0f) + 4.0f;
        }
        if (cfg.weapon_enabled) {
            below_y += draw_weapon_esp(dl, font, cfg, p.box, p.weapon, p.weapon_class, below_y,
                                       fade) +
                       2.0f;
        }
        if (cfg.distance_enabled) {
            draw_distance_esp(dl, font, cfg, p.box, p.distance_m, below_y, fade);
        }
    }

    void render_impl(float screen_w, float screen_h, float delta_time) {
        const double wall = now_seconds();
        float dt = delta_time;
        if (dt <= 0.0f) {
            dt = last_clock > 0.0 ? static_cast<float>(std::min(0.1, wall - last_clock))
                                  : (1.0f / 60.0f);
        }
        dt = clampf(dt, 0.0f, 0.1f);
        last_clock = wall;
        anim_time += dt;

        if (!initialized || !valid_ptr(client_base)) return;
        if (cfg.stream_proof && is_streaming_active()) return;
        if (!cfg.enabled) return;
        if (!ImGui::GetCurrentContext()) return;

        ImFont* font = mono_font != nullptr ? mono_font : ImGui::GetFont();
        if (font == nullptr) return;
        const ImDrawList* bg = ImGui::GetBackgroundDrawList();
        ImDrawList* dl = const_cast<ImDrawList*>(bg);
        if (dl == nullptr) return;

        if (screen_w <= 0.0f) screen_w = ImGui::GetIO().DisplaySize.x;
        if (screen_h <= 0.0f) screen_h = ImGui::GetIO().DisplaySize.y;
        if (screen_w <= 1.0f || screen_h <= 1.0f) return;

        float matrix[16] = {};
        if (!read_bytes(client_base + cfg.offsets.dwViewMatrix, matrix, sizeof(matrix))) return;
        bool matrix_ok = true;
        for (float v : matrix) {
            if (!std::isfinite(v)) {
                matrix_ok = false;
                break;
            }
        }
        if (!matrix_ok) return;

        std::uintptr_t local_pawn = 0;
        const bool have_local =
            read_ptr(client_base + cfg.offsets.dwLocalPlayerPawn, local_pawn);
        int local_team = 0;
        Vec3 local_origin{};
        bool have_local_origin = false;
        if (have_local) {
            std::uint8_t team = 0;
            if (read(local_pawn + cfg.offsets.m_iTeamNum, team)) local_team = team;
            std::uintptr_t local_scene = 0;
            have_local_origin = read_origin(local_pawn, local_origin, local_scene);
        }

        std::uintptr_t list = 0;
        if (!read_ptr(client_base + cfg.offsets.dwEntityList, list)) return;

        std::unordered_set<std::uintptr_t> seen;
        seen.reserve(96);

        const float inv_fade_step = dt > 0.0f ? dt / 0.15f : 1.0f;
        for (int index = 1; index <= 64; ++index) {
            std::uintptr_t controller_entity = 0;
            if (!read_entity(list, index, controller_entity)) continue;

            std::uintptr_t pawn = 0;
            std::uintptr_t controller = controller_entity;
            bool got_pawn = false;
            if (cfg.offsets.m_hPlayerPawn != 0) {
                std::uint32_t handle = 0;
                if (read(controller_entity + cfg.offsets.m_hPlayerPawn, handle)) {
                    const int pawn_index = static_cast<int>(handle & 0x7FFFu);
                    if (pawn_index > 0 && pawn_index != 0x7FFF &&
                        read_entity(list, pawn_index, pawn)) {
                        got_pawn = true;
                    }
                }
            }
            if (!got_pawn) {
                // Some builds put pawns directly in EntityList slots.
                pawn = controller_entity;
                controller = 0;
            }
            if (!valid_ptr(pawn) || (have_local && pawn == local_pawn)) continue;
            if (!seen.insert(pawn).second) continue;

            std::uintptr_t scene = 0;
            Vec3 origin{};
            if (!read_origin(pawn, origin, scene)) continue;

            if (cfg.offsets.m_bDormant != 0) {
                std::uint8_t dormant = 0;
                if (read(scene + cfg.offsets.m_bDormant, dormant) && cfg.dormant_check &&
                    dormant != 0) {
                    continue;
                }
            }
            if (cfg.ignore_dead && cfg.offsets.m_iLifeState != 0) {
                std::uint8_t life = 0;
                if (read(pawn + cfg.offsets.m_iLifeState, life) && life != 0) continue;
            }

            int health = 0;
            if (!read(pawn + cfg.offsets.m_iHealth, health) || health <= 0 || health > 1000) {
                continue;
            }

            std::uint8_t team_byte = 0;
            read(pawn + cfg.offsets.m_iTeamNum, team_byte);
            const int team = static_cast<int>(team_byte);
            const bool teammate = team != 0 && local_team != 0 && team == local_team;
            if (cfg.team_check && teammate) continue;

            float distance_m = 0.0f;
            if (have_local_origin) {
                const Vec3 delta = origin - local_origin;
                distance_m = vec_length(delta) * 0.0254f;
            }
            if (cfg.max_distance > 0.0f && have_local_origin && distance_m > cfg.max_distance) {
                continue;
            }

            PlayerDraw player;
            player.pawn = pawn;
            player.teammate = teammate;
            player.health = health;
            player.distance_m = distance_m;
            if (controller != 0) read_name(controller, player.name);
            player.weapon_class = WeaponClass::Generic;
            if (cfg.weapon_enabled) {
                player.weapon = read_weapon(pawn, list, player.weapon_class);
            }

            // Skeleton bones: scene + m_modelState, bone array pointer at
            // modelState + m_boneArray, each bone 0x20 bytes.
            std::uintptr_t bone_array = 0;
            bool have_bones = false;
            if (cfg.offsets.m_modelState != 0 && cfg.offsets.m_boneArray != 0) {
                have_bones =
                    read_ptr(scene + cfg.offsets.m_modelState + cfg.offsets.m_boneArray,
                             bone_array);
            }
            Vec3 head_world = origin + Vec3{0.0f, 0.0f, 72.0f};
            if (have_bones) {
                Vec3 head_bone;
                if (read_bone_world(bone_array, cfg.offsets.head_bone, head_bone)) {
                    head_world = head_bone;
                }
            }
            if (!world_to_screen(matrix, head_world, screen_w, screen_h, player.head_screen)) {
                continue;
            }
            if (!world_to_screen(matrix, origin, screen_w, screen_h, player.feet_screen)) {
                continue;
            }
            if (have_bones) {
                for (int i = 0; i < kMaxBones; ++i) {
                    Vec3 bw;
                    if (!read_bone_world(bone_array, i, bw)) continue;
                    // Ignore stale/unrelated bone slots and reject bone data
                    // from another entity (keep points within 180 units).
                    const Vec3 d = bw - origin;
                    if (std::fabs(d.x) > 180.0f || std::fabs(d.y) > 180.0f ||
                        std::fabs(d.z) > 180.0f) {
                        continue;
                    }
                    ImVec2 bs;
                    if (!world_to_screen(matrix, bw, screen_w, screen_h, bs)) continue;
                    const std::size_t idx = static_cast<std::size_t>(i);
                    player.bone_screen[idx] = bs;
                    player.bone_valid[idx] = true;
                }
            }

            const float top = std::min(player.head_screen.y, player.feet_screen.y);
            const float bottom = std::max(player.head_screen.y, player.feet_screen.y);
            const float height = bottom - top;
            if (height < 4.0f || height > screen_h * 3.0f) continue;
            float width = std::max(6.0f, height * 0.45f);
            float cx = (player.head_screen.x + player.feet_screen.x) * 0.5f;

            // Tighten width/center using projected bone extents when sane.
            float min_x = FLT_MAX, max_x = -FLT_MAX;
            int valid_points = 0;
            for (int i = 0; i < kMaxBones; ++i) {
                const std::size_t idx = static_cast<std::size_t>(i);
                if (!player.bone_valid[idx]) continue;
                const ImVec2& bp = player.bone_screen[idx];
                if (bp.y < top - height * 0.1f || bp.y > bottom + height * 0.1f) continue;
                min_x = std::min(min_x, bp.x);
                max_x = std::max(max_x, bp.x);
                ++valid_points;
            }
            if (valid_points >= 3 && max_x > min_x) {
                const float span = max_x - min_x + height * 0.06f;
                if (span > width * 0.70f && span < height * 0.95f) {
                    width = span;
                    cx = (min_x + max_x) * 0.5f;
                }
            }
            player.box = BoxRect{cx - width * 0.5f, top, width, height};
            player.have_box = true;
            player.on_screen = player.box.x < screen_w && player.box.right() > 0.0f &&
                               player.box.y < screen_h && player.box.bottom() > 0.0f;
            if (!player.on_screen) continue;

            if (cfg.offsets.m_entitySpottedState != 0 && cfg.offsets.m_bSpotted != 0) {
                std::uint8_t spotted = 0;
                if (read(pawn + cfg.offsets.m_entitySpottedState + cfg.offsets.m_bSpotted,
                         spotted)) {
                    player.visible = spotted != 0;
                }
            }

            // Bounding-box based humanoid neon silhouette mask.
            player.silhouette = make_humanoid_silhouette(player.box.x, player.box.y, player.box.w, player.box.h);

            const float target_alpha =
                (cfg.visible_check && !player.visible) ? clamp01(cfg.invisible_opacity) : 1.0f;
            EntityState& state = states[pawn];
            state.last_seen = wall;
            if (state.alpha < target_alpha) {
                state.alpha = std::min(target_alpha, state.alpha + inv_fade_step);
            } else if (state.alpha > target_alpha) {
                state.alpha = std::max(target_alpha, state.alpha - inv_fade_step);
            }

            draw_player(dl, font, player, state.alpha);
        }

        for (auto it = states.begin(); it != states.end();) {
            if (wall - it->second.last_seen > 5.0) {
                it = states.erase(it);
            } else {
                ++it;
            }
        }
    }

    void render_settings_ui_impl(Esp& esp) {
        if (!ImGui::GetCurrentContext()) return;
        ImFont* font = mono_font != nullptr ? mono_font : ImGui::GetFont();
        if (font == nullptr) return;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float dt = clampf(ImGui::GetIO().DeltaTime, 0.0f, 0.1f);
        update_group_ui(dt);

        const UiStyle st = make_ui_style(cfg);
        const float width = std::max(300.0f, ImGui::GetContentRegionAvail().x);
        const ImVec2 start = ImGui::GetCursorScreenPos();
        float y = start.y;
        const float x = start.x;
        const float row_h = 34.0f;
        constexpr float kGap = 6.0f;

        bool* enabled_flags[kGroupCount] = {
            &cfg.enabled,         &cfg.box_enabled,      &cfg.silhouette_enabled,
            &cfg.health_enabled,  &cfg.name_enabled,     &cfg.weapon_enabled,
            &cfg.distance_enabled, &cfg.skeleton_enabled,
        };

        std::vector<SettingSpec> specs;
        for (std::size_t gi = 0; gi < kGroupCount; ++gi) {
            const GroupId gid = static_cast<GroupId>(gi);
            GroupUi& ui = group_ui[gi];
            const bool open = cfg.panel_open[gi];
            const bool enabled = enabled_flags[gi] != nullptr && *enabled_flags[gi];

            build_group_specs(gid, cfg, specs);
            float content_h = 2.0f + 8.0f + 8.0f;
            for (const SettingSpec& spec : specs) content_h += setting_height(spec);
            const float ease = ease_out_cubic(ui.expand);
            const float anim_h = content_h * ease;

            // --- Compact function row ---
            const ImVec2 rmin{x, y};
            const ImVec2 rmax{x + width, y + row_h};
            const bool row_hover = ImGui::IsMouseHoveringRect(rmin, rmax, false) &&
                                   ImGui::IsWindowHovered();
            dl->AddRectFilled(rmin, rmax,
                              to_u32(row_hover ? st.card_hover : st.card_bg, 0.96f), 6.0f);
            dl->AddRect(rmin, rmax,
                        to_u32(open ? st.accent_muted
                                    : (row_hover ? mix_color(st.card_border, st.accent_muted, 0.6f)
                                                 : st.card_border)),
                        6.0f, 0, 1.0f);
            if (open) {
                dl->AddRectFilled(ImVec2{rmin.x, rmin.y + 5.0f},
                                  ImVec2{rmin.x + 3.0f, rmax.y - 5.0f}, to_u32(st.accent),
                                  1.5f);
            }

            ImGui::PushID(static_cast<int>(gi));

            // Toggle (36x18 capsule in a 40x24 hit area).
            const ImVec2 t_hit_min{x + 7.0f, y + (row_h - 22.0f) * 0.5f};
            ImGui::SetCursorScreenPos(t_hit_min);
            const bool toggle_clicked = ImGui::InvisibleButton("##toggle", ImVec2{44.0f, 22.0f});
            const bool toggle_hover = ImGui::IsItemHovered();
            if (toggle_hover) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            if (toggle_clicked && enabled_flags[gi] != nullptr) {
                *enabled_flags[gi] = !*enabled_flags[gi];
            }
            {
                const float t = ease_out_cubic(ui.toggle);
                const ImVec2 cmin{x + 10.0f, y + (row_h - 18.0f) * 0.5f};
                const ImVec2 cmax{cmin.x + 36.0f, cmin.y + 18.0f};
                const Color accent = enabled ? st.accent : st.accent_muted;
                if (t > 0.02f) {
                    ui_glow_rect(dl, cmin, cmax, 9.0f, accent, t * (toggle_hover ? 1.0f : 0.7f));
                }
                const Color bg = mix_color(Color{0.102f, 0.082f, 0.110f, 1.0f},
                                           enabled ? st.accent : st.accent_muted, t);
                dl->AddRectFilled(cmin, cmax, to_u32(bg), 9.0f);
                dl->AddRect(cmin, cmax,
                            to_u32(toggle_hover ? st.accent_hover : st.accent_muted), 9.0f, 0,
                            1.0f);
                const ImVec2 knob{cmin.x + 9.0f + t * 18.0f, cmin.y + 9.0f};
                dl->AddCircleFilled(knob, 6.2f,
                                    to_u32(mix_color(Color{0.49f, 0.46f, 0.53f, 1.0f},
                                                     Color{1.0f, 0.90f, 0.92f, 1.0f}, t)),
                                    16);
            }

            // Title.
            const char* title = kGroupTitles[gi];
            const float title_size = 13.0f;
            const ImVec2 title_sz = text_size(font, title_size, title);
            const Color title_col = enabled ? st.text : st.text_secondary;
            ui_text(dl, font, ImVec2{x + 56.0f, y + (row_h - title_sz.y) * 0.5f}, title_size,
                    title_col, title);

            // Dotted leader from title to gear.
            {
                const float dots_start = x + 56.0f + title_sz.x + 8.0f;
                const float dots_end = x + width - 42.0f;
                if (dots_end > dots_start + 4.0f) {
                    const ImU32 dot_col = to_u32(with_alpha(st.accent_muted, 0.55f));
                    for (float dx = dots_start; dx < dots_end; dx += 5.0f) {
                        dl->AddCircleFilled(ImVec2{dx, y + row_h * 0.5f}, 1.0f, dot_col, 8);
                    }
                }
            }

            // Gear button (hover neon glow, rotates 90 degrees when open).
            const ImVec2 g_min{x + width - 34.0f, y + 5.0f};
            ImGui::SetCursorScreenPos(g_min);
            const bool gear_clicked = ImGui::InvisibleButton("##gear", ImVec2{24.0f, 24.0f});
            const bool gear_hover = ImGui::IsItemHovered();
            if (gear_hover) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            const float hover_step = dt / 0.12f;
            if (gear_hover) {
                ui.gear_hover = std::min(1.0f, ui.gear_hover + hover_step);
            } else {
                ui.gear_hover = std::max(0.0f, ui.gear_hover - hover_step);
            }
            if (gear_clicked) {
                cfg.panel_open[gi] = !cfg.panel_open[gi];
            }
            {
                const float hov = ease_out_cubic(ui.gear_hover);
                const Color gcol = mix_color(enabled ? st.text_secondary : st.text_disabled,
                                             st.accent_hover, hov);
                const Color gcolor = open ? st.accent_hover : gcol;
                const float glow = (open ? 0.65f : 0.0f) + hov * 0.65f;
                draw_gear_icon(dl, ImVec2{g_min.x + 12.0f, g_min.y + 12.0f}, 7.2f,
                               ease * (kPi * 0.5f), gcolor, glow);
            }

            // --- Animated settings block (clipped while animating) ---
            if (ui.expand > 0.0005f) {
                const float clip_y0 = rmax.y;
                const float clip_y1 = clip_y0 + anim_h;
                ImGui::PushClipRect(ImVec2{x, clip_y0}, ImVec2{x + width, clip_y1}, true);
                ImDrawList* cdl = ImGui::GetWindowDrawList();
                const ImVec2 block_min{x, clip_y0 + 2.0f};
                const ImVec2 block_max{x + width, clip_y0 + content_h};
                cdl->AddRectFilled(block_min, block_max,
                                   to_u32(Color{0.035f, 0.027f, 0.037f, 0.96f}), 5.0f);
                cdl->AddRect(block_min, block_max, to_u32(st.card_border), 5.0f, 0, 1.0f);
                cdl->AddRectFilled(ImVec2{x + 8.0f, clip_y0 + 6.0f},
                                   ImVec2{x + width - 8.0f, clip_y0 + 7.0f},
                                   to_u32(with_alpha(st.accent_muted, 0.45f)));

                float sy = clip_y0 + 2.0f + 8.0f;
                const float sx = x + 10.0f;
                const float sw = width - 20.0f;
                const bool dim = !enabled;
                for (std::size_t si = 0; si < specs.size(); ++si) {
                    const float rh = setting_height(specs[si]);
                    ImGui::PushID(static_cast<int>(si));
                    draw_setting_spec(st, cdl, font, specs[si], sx, sy, sw, rh, dim);
                    ImGui::PopID();
                    sy += rh;
                }
                ImGui::PopClipRect();
            }

            ImGui::PopID();

            y += row_h + anim_h + kGap;
        }

        // Footer buttons: Save / Load / Reset + config path.
        {
            const float btn_gap = 6.0f;
            const float btn_w = (width - btn_gap * 2.0f) / 3.0f;
            const float btn_h = 26.0f;
            if (ui_small_button(st, dl, font, "##esp_save", "SAVE JSON", x, y, btn_w, btn_h,
                                true)) {
                if (esp.save_config()) {
                    status_message = "config saved";
                    status_until = now_seconds() + 2.5;
                } else {
                    status_message = "save failed";
                    status_until = now_seconds() + 2.5;
                }
            }
            if (ui_small_button(st, dl, font, "##esp_load", "LOAD JSON", x + btn_w + btn_gap, y,
                                btn_w, btn_h, false)) {
                if (esp.load_config(config_path)) {
                    for (GroupUi& gui : group_ui) gui.init = false;
                    status_message = "config loaded";
                    status_until = now_seconds() + 2.5;
                } else {
                    status_message = "load failed";
                    status_until = now_seconds() + 2.5;
                }
            }
            if (ui_small_button(st, dl, font, "##esp_reset", "RESET", x + (btn_w + btn_gap) * 2.0f,
                                y, btn_w, btn_h, false)) {
                const auto panels = cfg.panel_open;
                const Offsets offsets = cfg.offsets;
                cfg = Config{};
                cfg.panel_open = panels;
                cfg.offsets = offsets;
                for (GroupUi& gui : group_ui) gui.init = false;
                status_message = "defaults restored";
                status_until = now_seconds() + 2.5;
                esp.save_config();
            }
            y += btn_h + 6.0f;
            const std::string path_line = "config: " + config_path;
            ui_text_clipped(dl, font, ImVec2{x + 2.0f, y}, width - 4.0f, 10.5f,
                            st.text_secondary, path_line);
            y += 16.0f;
            if (status_until > now_seconds()) {
                ui_text_clipped(dl, font, ImVec2{x + 2.0f, y}, width - 4.0f, 10.5f,
                                st.accent_hover, status_message);
                y += 14.0f;
            }
        }

        // Reserve layout height for the whole custom-drawn panel.
        ImGui::SetCursorScreenPos(ImVec2{x, y});
        ImGui::Dummy(ImVec2{width, 1.0f});
    }
};

// ---------------------------------------------------------------------------
// Public API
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
    for (auto& gui : impl_->group_ui) gui = Impl::GroupUi{};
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
    for (auto& gui : impl_->group_ui) gui = Impl::GroupUi{};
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
    impl_->render_settings_ui_impl(*this);
}

} // namespace x3d::esp
