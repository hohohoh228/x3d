#include "menu.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace x3d::ui {

namespace {

constexpr float kHeaderHeight = 44.0f;
constexpr float kSidebarWidth = 180.0f;
constexpr float kFooterHeight = 26.0f;
constexpr float kMinWindowW = 640.0f;
constexpr float kMinWindowH = 420.0f;
constexpr float kResizeGrip = 6.0f;

constexpr const char* kTabs[] = {"ESP", "VISUAL", "COMBAT", "MISC", "CONFIG"};
constexpr int kTabCount = 5;

struct Rect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
};

inline float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

ImU32 to_u32(const Color& c, float alpha_mul = 1.0f) {
    const int r = static_cast<int>(std::lround(clamp01(c.r) * 255.0f));
    const int g = static_cast<int>(std::lround(clamp01(c.g) * 255.0f));
    const int b = static_cast<int>(std::lround(clamp01(c.b) * 255.0f));
    const int a = static_cast<int>(std::lround(clamp01(c.a * alpha_mul) * 255.0f));
    return IM_COL32(r, g, b, a);
}

Color mix_color(const Color& a, const Color& b, float t) {
    t = clamp01(t);
    return Color{a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t,
                 a.a + (b.a - a.a) * t};
}

float ease_out_cubic(float t) {
    t = clamp01(t);
    const float inv = 1.0f - t;
    return 1.0f - inv * inv * inv;
}

std::string color_to_hex(const Color& c) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X%02X",
                  static_cast<int>(std::lround(clamp01(c.r) * 255.0f)),
                  static_cast<int>(std::lround(clamp01(c.g) * 255.0f)),
                  static_cast<int>(std::lround(clamp01(c.b) * 255.0f)),
                  static_cast<int>(std::lround(clamp01(c.a) * 255.0f)));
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
        } else if (j.is_array() && (j.size() == 3 || j.size() == 4)) {
            Color c = fallback;
            c.r = clamp01(j[0].get<float>());
            c.g = clamp01(j[1].get<float>());
            c.b = clamp01(j[2].get<float>());
            if (j.size() == 4) c.a = clamp01(j[3].get<float>());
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
            return std::clamp(static_cast<int>(std::lround(it->get<double>())), lo, hi);
        }
    } catch (...) {
    }
    return fallback;
}

Color json_color(const nlohmann::json& j, const char* key, const Color& fallback) {
    const auto it = j.find(key);
    if (it == j.end()) return fallback;
    return color_from_json(*it, fallback);
}

std::string json_string(const nlohmann::json& j, const char* key, const std::string& fallback,
                        std::size_t max_len) {
    const auto it = j.find(key);
    if (it == j.end()) return fallback;
    try {
        if (it->is_string()) {
            std::string s = it->get<std::string>();
            if (s.size() > max_len) s.resize(max_len);
            return s;
        }
    } catch (...) {
    }
    return fallback;
}

std::string default_config_path() {
#if defined(_WIN32)
    const char* base = std::getenv("LOCALAPPDATA");
    if (base == nullptr || *base == '\0') base = std::getenv("APPDATA");
    std::string root = (base != nullptr && *base != '\0') ? base : ".";
    return root + "\\x3d\\menu.json";
#else
    const char* xdg = std::getenv("XDG_CONFIG_HOME");
    if (xdg != nullptr && *xdg != '\0') return std::string(xdg) + "/x3d/menu.json";
    const char* home = std::getenv("HOME");
    return std::string((home != nullptr && *home != '\0') ? home : ".") +
           "/.config/x3d/menu.json";
#endif
}

std::string key_name(ImGuiKey key) {
    const char* name = ImGui::GetKeyName(key);
    if (name == nullptr || *name == '\0') return "NONE";
    return std::string(name);
}

bool is_mouse_key(ImGuiKey key) {
    return key == ImGuiKey_MouseLeft || key == ImGuiKey_MouseRight ||
           key == ImGuiKey_MouseMiddle || key == ImGuiKey_MouseX1 ||
           key == ImGuiKey_MouseX2 || key == ImGuiKey_MouseWheelX ||
           key == ImGuiKey_MouseWheelY;
}

nlohmann::json config_to_json(const Config& c) {
    using nlohmann::json;
    json j;
    j["version"] = 1;
    j["accent"] = color_to_hex(c.accent);
    j["accent_hover"] = color_to_hex(c.accent_hover);
    j["accent_muted"] = color_to_hex(c.accent_muted);
    j["window_bg"] = color_to_hex(c.window_bg);
    j["bg_top"] = color_to_hex(c.bg_top);
    j["bg_bottom"] = color_to_hex(c.bg_bottom);
    j["border"] = color_to_hex(c.border);
    j["card_bg"] = color_to_hex(c.card_bg);
    j["card_border"] = color_to_hex(c.card_border);
    j["text"] = color_to_hex(c.text);
    j["text_secondary"] = color_to_hex(c.text_secondary);
    j["text_disabled"] = color_to_hex(c.text_disabled);
    j["separator"] = color_to_hex(c.separator);
    j["online"] = color_to_hex(c.online);
    j["window_opacity"] = c.window_opacity;
    j["glow_intensity"] = c.glow_intensity;
    j["corner_radius"] = c.corner_radius;
    j["scanline_opacity"] = c.scanline_opacity;
    j["scanlines"] = c.scanlines;
    j["vignette"] = c.vignette;
    j["noise"] = c.noise;
    j["animation_speed"] = c.animation_speed;
    j["window_width"] = c.window_width;
    j["window_height"] = c.window_height;
    j["window_x"] = c.window_x;
    j["window_y"] = c.window_y;
    j["active_tab"] = c.active_tab;
    j["esp_enabled"] = c.esp_enabled;
    j["boxes"] = c.boxes;
    j["names"] = c.names;
    j["health"] = c.health;
    j["team_check"] = c.team_check;
    j["skeleton"] = c.skeleton;
    j["snaplines"] = c.snaplines;
    j["visible_check"] = c.visible_check;
    j["stream_proof"] = c.stream_proof;
    j["show_fps"] = c.show_fps;
    j["fov"] = c.fov;
    j["max_distance"] = c.max_distance;
    j["smoothing"] = c.smoothing;
    j["box_style"] = c.box_style;
    j["box_color"] = color_to_hex(c.box_color);
    j["weapon_mode"] = c.weapon_mode;
    j["menu_key"] = static_cast<int>(c.menu_key);
    j["close_key"] = static_cast<int>(c.close_key);
    j["profile_name"] = c.profile_name;
    j["version_label"] = c.version;
    return j;
}

void config_from_json(const nlohmann::json& j, Config& c) {
    if (!j.is_object()) return;
    c.accent = json_color(j, "accent", c.accent);
    c.accent_hover = json_color(j, "accent_hover", c.accent_hover);
    c.accent_muted = json_color(j, "accent_muted", c.accent_muted);
    c.window_bg = json_color(j, "window_bg", c.window_bg);
    c.bg_top = json_color(j, "bg_top", c.bg_top);
    c.bg_bottom = json_color(j, "bg_bottom", c.bg_bottom);
    c.border = json_color(j, "border", c.border);
    c.card_bg = json_color(j, "card_bg", c.card_bg);
    c.card_border = json_color(j, "card_border", c.card_border);
    c.text = json_color(j, "text", c.text);
    c.text_secondary = json_color(j, "text_secondary", c.text_secondary);
    c.text_disabled = json_color(j, "text_disabled", c.text_disabled);
    c.separator = json_color(j, "separator", c.separator);
    c.online = json_color(j, "online", c.online);
    c.window_opacity = json_float(j, "window_opacity", c.window_opacity, 0.25f, 1.0f);
    c.glow_intensity = json_float(j, "glow_intensity", c.glow_intensity, 0.0f, 1.0f);
    c.corner_radius = json_float(j, "corner_radius", c.corner_radius, 0.0f, 24.0f);
    c.scanline_opacity = json_float(j, "scanline_opacity", c.scanline_opacity, 0.0f, 0.35f);
    c.scanlines = json_bool(j, "scanlines", c.scanlines);
    c.vignette = json_bool(j, "vignette", c.vignette);
    c.noise = json_bool(j, "noise", c.noise);
    c.animation_speed = json_float(j, "animation_speed", c.animation_speed, 0.2f, 3.0f);
    c.window_width = json_float(j, "window_width", c.window_width, kMinWindowW, 8192.0f);
    c.window_height = json_float(j, "window_height", c.window_height, kMinWindowH, 8192.0f);
    c.window_x = json_float(j, "window_x", c.window_x, -8192.0f, 8192.0f);
    c.window_y = json_float(j, "window_y", c.window_y, -8192.0f, 8192.0f);
    c.active_tab = json_int(j, "active_tab", c.active_tab, 0, kTabCount - 1);
    c.esp_enabled = json_bool(j, "esp_enabled", c.esp_enabled);
    c.boxes = json_bool(j, "boxes", c.boxes);
    c.names = json_bool(j, "names", c.names);
    c.health = json_bool(j, "health", c.health);
    c.team_check = json_bool(j, "team_check", c.team_check);
    c.skeleton = json_bool(j, "skeleton", c.skeleton);
    c.snaplines = json_bool(j, "snaplines", c.snaplines);
    c.visible_check = json_bool(j, "visible_check", c.visible_check);
    c.stream_proof = json_bool(j, "stream_proof", c.stream_proof);
    c.show_fps = json_bool(j, "show_fps", c.show_fps);
    c.fov = json_float(j, "fov", c.fov, 1.0f, 180.0f);
    c.max_distance = json_float(j, "max_distance", c.max_distance, 10.0f, 2000.0f);
    c.smoothing = json_float(j, "smoothing", c.smoothing, 0.0f, 100.0f);
    c.box_style = json_int(j, "box_style", c.box_style, 0, 3);
    c.box_color = json_color(j, "box_color", c.box_color);
    c.weapon_mode = json_int(j, "weapon_mode", c.weapon_mode, 0, 1);
    const int menu_key = json_int(j, "menu_key", static_cast<int>(c.menu_key),
                                  static_cast<int>(ImGuiKey_NamedKey_BEGIN),
                                  static_cast<int>(ImGuiKey_NamedKey_END) - 1);
    const int close_key = json_int(j, "close_key", static_cast<int>(c.close_key),
                                   static_cast<int>(ImGuiKey_NamedKey_BEGIN),
                                   static_cast<int>(ImGuiKey_NamedKey_END) - 1);
    c.menu_key = static_cast<ImGuiKey>(menu_key);
    c.close_key = static_cast<ImGuiKey>(close_key);
    c.profile_name = json_string(j, "profile_name", c.profile_name, 24);
    c.version = json_string(j, "version_label", c.version, 16);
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

} // namespace

// ---------------------------------------------------------------------------
// Menu implementation
// ---------------------------------------------------------------------------
struct Menu::Impl {
    Config cfg;
    std::string config_path;
    ImFont* font = nullptr;
    bool open = true;
    bool minimized = false;
    bool panic_requested = false;
    PanicCallback panic_callback;

    float appear = 0.0f;
    float content_fade = 1.0f;
    int previous_tab = 0;
    float anim_time = 0.0f;
    double last_wall = 0.0;
    float alpha = 1.0f;
    float content_alpha = 1.0f;

    int hover_zone = 0;
    bool resizing = false;
    int resize_zone = 0;
    ImVec2 resize_mouse0{0.0f, 0.0f};
    Rect resize_rect0{};
    bool dragging = false;
    ImVec2 drag_mouse0{0.0f, 0.0f};
    float drag_x0 = 0.0f;
    float drag_y0 = 0.0f;
    float saved_height = 580.0f;

    std::unordered_map<ImGuiID, float> anims;
    ImGuiID editing_slider = 0;
    char edit_buffer[64] = {};
    bool edit_first_frame = false;
    ImGuiID waiting_keybind = 0;
    bool dirty = false;
    double dirty_at = 0.0;

    // Current card layout state.
    ImDrawList* dl = nullptr;
    float card_x = 0.0f;
    float card_y = 0.0f;
    float card_w = 0.0f;
    float card_h = 0.0f;
    int row_index = 0;

    ImFont* active_font() const { return font != nullptr ? font : ImGui::GetFont(); }

    ImVec2 text_size(const std::string& text, float size) const {
        ImFont* f = active_font();
        if (f == nullptr || text.empty() || size <= 0.0f) return ImVec2{0.0f, 0.0f};
        return f->CalcTextSizeA(size, FLT_MAX, 0.0f, text.c_str());
    }

    void draw_text(const std::string& text, const ImVec2& pos, float size, const Color& color,
                   float alpha_mul = 1.0f) {
        ImFont* f = active_font();
        if (f == nullptr || dl == nullptr || text.empty()) return;
        dl->AddText(f, size, pos, to_u32(color, alpha_mul), text.c_str());
    }

    void draw_text_centered(const std::string& text, const ImVec2& center, float size,
                            const Color& color, float alpha_mul = 1.0f) {
        const ImVec2 ts = text_size(text, size);
        draw_text(text, ImVec2{center.x - ts.x * 0.5f, center.y - ts.y * 0.5f}, size, color,
                  alpha_mul);
    }

    void draw_text_glow(const std::string& text, const ImVec2& pos, float size,
                        const Color& color, float alpha_mul = 1.0f, float glow = 1.0f) {
        if (glow > 0.01f) {
            const int layers = 3;
            for (int i = layers; i >= 1; --i) {
                const float off = static_cast<float>(i) * 0.8f;
                draw_text(text, ImVec2{pos.x - off, pos.y}, size, color,
                          alpha_mul * 0.12f * glow);
                draw_text(text, ImVec2{pos.x + off, pos.y}, size, color,
                          alpha_mul * 0.12f * glow);
                draw_text(text, ImVec2{pos.x, pos.y - off}, size, color,
                          alpha_mul * 0.12f * glow);
                draw_text(text, ImVec2{pos.x, pos.y + off}, size, color,
                          alpha_mul * 0.12f * glow);
            }
        }
        draw_text(text, pos, size, color, alpha_mul);
    }

    float smooth(ImGuiID id, float target, float rate = 12.0f) {
        const ImGuiIO& io = ImGui::GetIO();
        const float dt = std::max(0.0f, std::min(io.DeltaTime, 0.1f));
        float& v = anims[id];
        const float speed = std::max(0.2f, cfg.animation_speed);
        const float k = clamp01(dt * rate * speed);
        v += (target - v) * k;
        return v;
    }

    // -----------------------------------------------------------------------
    // Custom widgets (all dark, draw-list based)
    // -----------------------------------------------------------------------
    ImVec2 row_pos() {
        const float y = card_y + 40.0f + static_cast<float>(row_index) * 30.0f;
        row_index += 1;
        return ImVec2{card_x + 16.0f, y};
    }

    void begin_card(const char* title, int rows) {
        dl = ImGui::GetWindowDrawList();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        card_x = p.x;
        card_y = p.y;
        card_w = std::max(220.0f, ImGui::GetContentRegionAvail().x - 8.0f);
        card_h = 46.0f + static_cast<float>(rows) * 30.0f + 6.0f;
        row_index = 0;
        const float r = cfg.corner_radius * 0.75f;
        dl->AddRectFilled(ImVec2{card_x, card_y}, ImVec2{card_x + card_w, card_y + card_h},
                          to_u32(cfg.card_bg, content_alpha), r);
        dl->AddRect(ImVec2{card_x, card_y}, ImVec2{card_x + card_w, card_y + card_h},
                    to_u32(cfg.card_border, content_alpha), r, 0, 1.0f);
        const float title_size = 13.0f;
        draw_text(title, ImVec2{card_x + 16.0f, card_y + 14.0f}, title_size, cfg.accent,
                  content_alpha);
        dl->AddLine(ImVec2{card_x + 16.0f, card_y + 35.0f},
                    ImVec2{card_x + card_w - 16.0f, card_y + 35.0f},
                    to_u32(cfg.separator, content_alpha), 1.0f);
        dl->AddLine(ImVec2{card_x + 16.0f, card_y + 35.0f},
                    ImVec2{card_x + 52.0f, card_y + 35.0f},
                    to_u32(cfg.accent, content_alpha * 0.9f), 1.5f);
    }

    void end_card() {
        ImGui::SetCursorScreenPos(ImVec2{card_x, card_y});
        ImGui::Dummy(ImVec2{card_w, card_h + 14.0f});
    }

    void draw_glow_rect(const ImVec2& a, const ImVec2& b, float rounding, const Color& c,
                        float strength) {
        const float g = clamp01(strength) * cfg.glow_intensity;
        if (g <= 0.01f) return;
        for (int i = 3; i >= 1; --i) {
            const float exp = static_cast<float>(i) * 2.0f;
            dl->AddRect(ImVec2{a.x - exp, a.y - exp}, ImVec2{b.x + exp, b.y + exp},
                        to_u32(c, 0.10f * g * content_alpha), rounding + exp, 0, 2.0f);
        }
    }

    bool toggle(const char* id, const char* label, bool* value) {
        const ImVec2 row = row_pos();
        const float width = card_w - 32.0f;
        draw_text(label, ImVec2{row.x, row.y + 7.0f}, 13.0f,
                  *value ? cfg.text : cfg.text_secondary, content_alpha);
        const ImVec2 bpos{row.x + width - 38.0f, row.y + 4.0f};
        ImGui::SetCursorScreenPos(bpos);
        const ImGuiID wid = ImGui::GetID(id);
        ImGui::InvisibleButton(id, ImVec2{40.0f, 20.0f});
        const bool hovered = ImGui::IsItemHovered();
        if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        bool changed = false;
        if (ImGui::IsItemClicked()) {
            *value = !*value;
            changed = true;
            dirty = true;
        }
        const float t = smooth(wid, *value ? 1.0f : 0.0f, 14.0f);
        const float hov = smooth(wid ^ 0x9e3779b9u, hovered ? 1.0f : 0.0f, 12.0f);
        const float rounding = 10.0f;
        const ImVec2 bmin{bpos.x, bpos.y};
        const ImVec2 bmax{bpos.x + 36.0f, bpos.y + 18.0f};
        if (t > 0.02f) draw_glow_rect(bmin, bmax, rounding, cfg.accent, t * (0.7f + 0.3f * hov));
        Color bg = mix_color(Color{0.102f, 0.102f, 0.133f, 1.0f}, cfg.accent, t);
        bg = mix_color(bg, cfg.accent_hover, (1.0f - t) * hov * 0.35f);
        dl->AddRectFilled(bmin, bmax, to_u32(bg, content_alpha), rounding);
        dl->AddRect(bmin, bmax,
                    to_u32(mix_color(cfg.border, cfg.accent_hover, hov * 0.8f), content_alpha),
                    rounding, 0, 1.0f);
        const float kx = bpos.x + 9.0f + t * 18.0f;
        const ImVec2 kc{kx, bpos.y + 9.0f};
        dl->AddCircleFilled(kc, 7.0f,
                            to_u32(mix_color(Color{0.478f, 0.478f, 0.533f, 1.0f},
                                             Color{1.0f, 0.88f, 0.90f, 1.0f}, t),
                                   content_alpha));
        return changed;
    }

    bool checkbox(const char* id, const char* label, bool* value) {
        const ImVec2 row = row_pos();
        const float width = card_w - 32.0f;
        ImGui::SetCursorScreenPos(row);
        const ImGuiID wid = ImGui::GetID(id);
        ImGui::InvisibleButton(id, ImVec2{width, 26.0f});
        const bool hovered = ImGui::IsItemHovered();
        if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        bool changed = false;
        if (ImGui::IsItemClicked()) {
            *value = !*value;
            changed = true;
            dirty = true;
        }
        const float hov = smooth(wid, hovered ? 1.0f : 0.0f, 12.0f);
        const ImVec2 bmin{row.x, row.y + 5.0f};
        const ImVec2 bmax{row.x + 16.0f, row.y + 21.0f};
        if (*value) draw_glow_rect(bmin, bmax, 3.0f, cfg.accent, 0.8f);
        dl->AddRectFilled(bmin, bmax,
                          to_u32(*value ? cfg.accent : Color{0.063f, 0.063f, 0.078f, 1.0f},
                                 content_alpha),
                          3.0f);
        dl->AddRect(bmin, bmax,
                    to_u32(mix_color(cfg.border, cfg.accent_hover, *value ? 1.0f : hov * 0.6f),
                           content_alpha),
                    3.0f, 0, *value ? 1.6f : 1.0f);
        if (*value) {
            dl->AddLine(ImVec2{row.x + 4.0f, row.y + 13.5f},
                        ImVec2{row.x + 7.5f, row.y + 17.0f},
                        to_u32(Color{0.063f, 0.063f, 0.078f, 1.0f}, content_alpha), 2.0f);
            dl->AddLine(ImVec2{row.x + 7.5f, row.y + 17.0f},
                        ImVec2{row.x + 13.0f, row.y + 9.5f},
                        to_u32(Color{0.063f, 0.063f, 0.078f, 1.0f}, content_alpha), 2.0f);
        }
        draw_text(label, ImVec2{row.x + 26.0f, row.y + 6.5f}, 13.0f,
                  mix_color(*value ? cfg.text : cfg.text_secondary, cfg.accent_hover, hov * 0.35f),
                  content_alpha);
        return changed;
    }

    bool slider(const char* id, const char* label, float* value, float min_value,
                float max_value, const char* fmt) {
        const ImVec2 row = row_pos();
        const float width = card_w - 32.0f;
        const float label_w = std::min(180.0f, width * 0.40f);
        const float track_x = row.x + label_w + 10.0f;
        const float track_w = std::max(40.0f, width - label_w - 86.0f);
        const float track_y = row.y + 14.0f;
        const float val_w = 62.0f;
        const ImVec2 val_min{row.x + width - val_w, row.y + 3.0f};
        const ImVec2 val_max{row.x + width, row.y + 25.0f};
        draw_text(label, ImVec2{row.x, row.y + 7.0f}, 13.0f, cfg.text_secondary, content_alpha);

        const ImGuiID wid = ImGui::GetID(id);
        ImGui::SetCursorScreenPos(ImVec2{track_x, row.y + 2.0f});
        ImGui::InvisibleButton(id, ImVec2{track_w, 24.0f});
        const bool hovered = ImGui::IsItemHovered();
        const bool active = ImGui::IsItemActive();
        if (hovered || active) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        bool changed = false;

        const bool double_clicked = hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
        if (double_clicked && editing_slider != wid) {
            editing_slider = wid;
            std::snprintf(edit_buffer, sizeof(edit_buffer), fmt, static_cast<double>(*value));
            edit_first_frame = true;
        }
        if (editing_slider != wid && active && ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
            !ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
            const float frac = clamp01((ImGui::GetIO().MousePos.x - track_x) / track_w);
            *value = min_value + frac * (max_value - min_value);
            changed = true;
            dirty = true;
        }

        const float frac = clamp01((*value - min_value) / std::max(1e-5f, max_value - min_value));
        const float hov = smooth(wid ^ 0x51ed270bu, hovered ? 1.0f : 0.0f, 12.0f);
        dl->AddRectFilled(ImVec2{track_x, track_y - 3.0f},
                          ImVec2{track_x + track_w, track_y + 3.0f},
                          to_u32(Color{0.102f, 0.102f, 0.133f, 1.0f}, content_alpha), 3.0f);
        if (frac > 0.002f) {
            const ImVec2 fmin{track_x, track_y - 3.0f};
            const ImVec2 fmax{track_x + track_w * frac, track_y + 3.0f};
            dl->AddRectFilledMultiColor(fmin, fmax,
                                        to_u32(cfg.accent_muted, content_alpha),
                                        to_u32(mix_color(cfg.accent_muted, cfg.accent, 0.65f),
                                               content_alpha),
                                        to_u32(cfg.accent, content_alpha),
                                        to_u32(mix_color(cfg.accent_muted, cfg.accent, 0.45f),
                                               content_alpha));
        }
        const ImVec2 knob{track_x + track_w * frac, track_y};
        if (cfg.glow_intensity > 0.01f) {
            dl->AddCircle(knob, 9.0f,
                          to_u32(cfg.accent, 0.22f * cfg.glow_intensity * content_alpha), 0,
                          2.0f);
            dl->AddCircle(knob, 12.0f,
                          to_u32(cfg.accent, 0.08f * cfg.glow_intensity * content_alpha), 0,
                          3.0f);
        }
        dl->AddCircleFilled(knob, 6.0f,
                            to_u32(mix_color(cfg.accent, cfg.accent_hover, hov), content_alpha));
        dl->AddCircle(knob, 6.0f, to_u32(cfg.accent_hover, content_alpha * 0.7f), 0, 1.0f);

        dl->AddRectFilled(val_min, val_max,
                          to_u32(Color{0.035f, 0.035f, 0.043f, 1.0f}, content_alpha), 4.0f);
        dl->AddRect(val_min, val_max, to_u32(cfg.accent_muted, content_alpha), 4.0f, 0, 1.0f);

        if (editing_slider == wid) {
            ImGui::SetCursorScreenPos(ImVec2{val_min.x - 2.0f, val_min.y - 2.0f});
            ImGui::SetNextItemWidth(val_w + 4.0f);
            if (edit_first_frame) {
                ImGui::SetKeyboardFocusHere();
                edit_first_frame = false;
            }
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2{3.0f, 4.0f});
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
            ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(7, 7, 9, 255));
            ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(16, 5, 9, 255));
            ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(20, 8, 12, 255));
            ImGui::PushStyleColor(ImGuiCol_Border, to_u32(cfg.accent, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, to_u32(cfg.text, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, to_u32(cfg.accent, 0.35f));
            const bool enter = ImGui::InputText("##slider_edit", edit_buffer, sizeof(edit_buffer),
                                                ImGuiInputTextFlags_EnterReturnsTrue |
                                                    ImGuiInputTextFlags_AutoSelectAll |
                                                    ImGuiInputTextFlags_CharsDecimal);
            const bool deactivated = ImGui::IsItemDeactivated();
            const bool escape = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
            ImGui::PopStyleColor(6);
            ImGui::PopStyleVar(2);
            if (enter || (deactivated && !escape)) {
                char* end = nullptr;
                const float parsed = std::strtof(edit_buffer, &end);
                if (end != edit_buffer && std::isfinite(parsed)) {
                    *value = clampf(parsed, min_value, max_value);
                    changed = true;
                    dirty = true;
                }
                editing_slider = 0;
            } else if (escape) {
                editing_slider = 0;
            }
        } else {
            char buf[48];
            std::snprintf(buf, sizeof(buf), fmt, static_cast<double>(*value));
            const ImVec2 ts = text_size(buf, 12.0f);
            draw_text(buf, ImVec2{val_min.x + (val_w - ts.x) * 0.5f,
                                  val_min.y + (val_max.y - val_min.y - ts.y) * 0.5f},
                      12.0f, cfg.text, content_alpha);
        }
        return changed;
    }

    bool combo(const char* id, const char* label, int* current, const char* const* items,
               int count) {
        const ImVec2 row = row_pos();
        const float width = card_w - 32.0f;
        const float btn_w = 190.0f;
        const ImVec2 bmin{row.x + width - btn_w, row.y + 2.0f};
        const ImVec2 bmax{row.x + width, row.y + 26.0f};
        draw_text(label, ImVec2{row.x, row.y + 7.0f}, 13.0f, cfg.text_secondary, content_alpha);
        ImGui::SetCursorScreenPos(bmin);
        const ImGuiID wid = ImGui::GetID(id);
        ImGui::InvisibleButton(id, ImVec2{btn_w, 24.0f});
        const bool hovered = ImGui::IsItemHovered();
        if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (ImGui::IsItemClicked()) ImGui::OpenPopup(id);
        const float hov = smooth(wid, hovered ? 1.0f : 0.0f, 12.0f);
        dl->AddRectFilled(bmin, bmax,
                          to_u32(mix_color(Color{0.043f, 0.043f, 0.055f, 1.0f},
                                           Color{0.09f, 0.035f, 0.05f, 1.0f}, hov),
                                 content_alpha),
                          4.0f);
        dl->AddRect(bmin, bmax,
                    to_u32(mix_color(cfg.card_border, cfg.accent_hover, hov), content_alpha),
                    4.0f, 0, 1.0f);
        const int safe_index = std::clamp(*current, 0, std::max(0, count - 1));
        draw_text(items[safe_index], ImVec2{bmin.x + 10.0f, bmin.y + 4.0f}, 13.0f, cfg.text,
                  content_alpha);
        const ImVec2 arrow{bmax.x - 14.0f, bmin.y + 11.0f};
        dl->AddTriangleFilled(ImVec2{arrow.x - 4.0f, arrow.y - 2.0f},
                              ImVec2{arrow.x + 4.0f, arrow.y - 2.0f},
                              ImVec2{arrow.x, arrow.y + 4.0f},
                              to_u32(mix_color(cfg.accent_muted, cfg.accent_hover, hov),
                                     content_alpha));
        bool changed = false;
        if (ImGui::BeginPopup(id)) {
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{6.0f, 6.0f});
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2{0.0f, 2.0f});
            ImGui::PushStyleColor(ImGuiCol_PopupBg, to_u32(Color{0.027f, 0.027f, 0.035f, 1.0f}));
            ImGui::PushStyleColor(ImGuiCol_Border, to_u32(cfg.border));
            ImGui::PushStyleColor(ImGuiCol_Header, to_u32(cfg.accent_muted, 0.45f));
            ImGui::PushStyleColor(ImGuiCol_HeaderHovered, to_u32(cfg.accent_muted, 0.60f));
            ImGui::PushStyleColor(ImGuiCol_HeaderActive, to_u32(cfg.accent, 0.75f));
            ImGui::PushStyleColor(ImGuiCol_Text, to_u32(cfg.text));
            for (int i = 0; i < count; ++i) {
                ImGui::PushID(i);
                const bool selected = i == *current;
                if (ImGui::Selectable(items[i], selected, 0, ImVec2{btn_w - 12.0f, 24.0f})) {
                    *current = i;
                    changed = true;
                    dirty = true;
                    ImGui::CloseCurrentPopup();
                }
                const ImVec2 rmin = ImGui::GetItemRectMin();
                const ImVec2 rmax = ImGui::GetItemRectMax();
                if (selected) {
                    ImGui::GetWindowDrawList()->AddRectFilled(
                        ImVec2{rmin.x, rmin.y + 4.0f}, ImVec2{rmin.x + 2.0f, rmax.y - 4.0f},
                        to_u32(cfg.accent));
                }
                ImGui::PopID();
            }
            ImGui::PopStyleColor(6);
            ImGui::PopStyleVar(2);
            ImGui::EndPopup();
        }
        return changed;
    }

    bool color_picker(const char* id, const char* label, Color& color) {
        const ImVec2 row = row_pos();
        const float width = card_w - 32.0f;
        draw_text(label, ImVec2{row.x, row.y + 7.0f}, 13.0f, cfg.text_secondary, content_alpha);
        const ImVec2 cpos{row.x + width - 26.0f, row.y + 2.0f};
        const ImVec2 center{cpos.x + 12.0f, cpos.y + 12.0f};
        ImGui::SetCursorScreenPos(cpos);
        const ImGuiID wid = ImGui::GetID(id);
        ImGui::InvisibleButton(id, ImVec2{24.0f, 24.0f});
        const bool hovered = ImGui::IsItemHovered();
        if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (ImGui::IsItemClicked()) ImGui::OpenPopup(id);
        const float hov = smooth(wid, hovered ? 1.0f : 0.0f, 12.0f);
        if (cfg.glow_intensity > 0.01f) {
            dl->AddCircle(center, 13.0f, to_u32(cfg.accent, 0.25f * cfg.glow_intensity),
                          0, 2.0f);
        }
        dl->AddCircleFilled(center, 10.0f, to_u32(color, content_alpha), 28);
        dl->AddCircle(center, 10.0f,
                      to_u32(mix_color(cfg.accent, cfg.accent_hover, hov), content_alpha), 28,
                      hovered ? 2.0f : 1.4f);
        bool changed = false;
        if (ImGui::BeginPopup(id)) {
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{10.0f, 10.0f});
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2{4.0f, 4.0f});
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
            ImGui::PushStyleColor(ImGuiCol_PopupBg, IM_COL32(7, 7, 9, 255));
            ImGui::PushStyleColor(ImGuiCol_Border, to_u32(cfg.border));
            ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(11, 11, 14, 255));
            ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(25, 10, 14, 255));
            ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(40, 12, 18, 255));
            ImGui::PushStyleColor(ImGuiCol_Text, to_u32(cfg.text));
            ImGui::PushStyleColor(ImGuiCol_SliderGrab, to_u32(cfg.accent));
            ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, to_u32(cfg.accent_hover));
            ImGui::PushStyleColor(ImGuiCol_CheckMark, to_u32(cfg.accent_hover));
            ImGui::PushStyleColor(ImGuiCol_Separator, to_u32(cfg.separator));
            float v[4] = {color.r, color.g, color.b, color.a};
            ImGui::SetNextItemWidth(230.0f);
            if (ImGui::ColorPicker4("##picker", v,
                                    ImGuiColorEditFlags_AlphaBar |
                                        ImGuiColorEditFlags_AlphaPreviewHalf |
                                        ImGuiColorEditFlags_DisplayRGB |
                                        ImGuiColorEditFlags_InputRGB)) {
                color = Color{clamp01(v[0]), clamp01(v[1]), clamp01(v[2]), clamp01(v[3])};
                changed = true;
                dirty = true;
            }
            ImGui::TextDisabled("%s", color_to_hex(color).c_str());
            ImGui::PopStyleColor(10);
            ImGui::PopStyleVar(3);
            ImGui::EndPopup();
        }
        return changed;
    }

    bool keybind(const char* id, const char* label, ImGuiKey* key) {
        const ImVec2 row = row_pos();
        const float width = card_w - 32.0f;
        const float cap_w = 132.0f;
        const ImVec2 cmin{row.x + width - cap_w, row.y + 2.0f};
        const ImVec2 cmax{row.x + width, row.y + 24.0f};
        draw_text(label, ImVec2{row.x, row.y + 7.0f}, 13.0f, cfg.text_secondary, content_alpha);
        ImGui::SetCursorScreenPos(cmin);
        const ImGuiID wid = ImGui::GetID(id);
        ImGui::InvisibleButton(id, ImVec2{cap_w, 24.0f});
        const bool hovered = ImGui::IsItemHovered();
        if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (ImGui::IsItemClicked()) waiting_keybind = wid;
        bool changed = false;
        if (waiting_keybind == wid) {
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
                waiting_keybind = 0;
            } else {
                for (int k = static_cast<int>(ImGuiKey_NamedKey_BEGIN);
                     k < static_cast<int>(ImGuiKey_NamedKey_END); ++k) {
                    const ImGuiKey key_value = static_cast<ImGuiKey>(k);
                    if (is_mouse_key(key_value)) continue;
                    if (ImGui::IsKeyPressed(key_value, false)) {
                        *key = key_value;
                        waiting_keybind = 0;
                        changed = true;
                        dirty = true;
                        break;
                    }
                }
            }
        } else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && hovered) {
            waiting_keybind = 0;
        }
        const bool waiting = waiting_keybind == wid;
        const float hov = smooth(wid, hovered ? 1.0f : 0.0f, 12.0f);
        if (waiting) draw_glow_rect(cmin, cmax, 4.0f, cfg.accent, 0.9f);
        dl->AddRectFilled(cmin, cmax,
                          to_u32(Color{0.043f, 0.043f, 0.055f, 1.0f}, content_alpha), 4.0f);
        dl->AddRect(cmin, cmax,
                    to_u32(waiting ? cfg.accent
                                   : mix_color(cfg.accent_muted, cfg.accent_hover, hov),
                           content_alpha),
                    4.0f, 0, waiting ? 1.6f : 1.0f);
        const std::string caption = waiting ? "[ ... ]" : ("[ " + key_name(*key) + " ]");
        draw_text_centered(caption, ImVec2{cmin.x + cap_w * 0.5f, cmin.y + 11.5f}, 12.0f,
                           waiting ? cfg.accent_hover : cfg.text, content_alpha);
        return changed;
    }

    bool button_dark(const char* id, const char* label, float width, bool primary) {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const ImVec2 size{width, 28.0f};
        ImGui::SetCursorScreenPos(p);
        const ImGuiID wid = ImGui::GetID(id);
        ImGui::InvisibleButton(id, size);
        const bool hovered = ImGui::IsItemHovered();
        if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        const bool clicked = ImGui::IsItemClicked();
        const float hov = smooth(wid, hovered ? 1.0f : 0.0f, 12.0f);
        const Color bg = primary
                             ? mix_color(cfg.accent_muted, cfg.accent, 0.45f + 0.45f * hov)
                             : mix_color(Color{0.055f, 0.055f, 0.065f, 1.0f},
                                         Color{0.12f, 0.045f, 0.065f, 1.0f}, hov);
        if (hovered && primary) {
            draw_glow_rect(p, ImVec2{p.x + size.x, p.y + size.y}, 5.0f, cfg.accent, 0.7f);
        }
        dl->AddRectFilled(p, ImVec2{p.x + size.x, p.y + size.y}, to_u32(bg, content_alpha),
                          5.0f);
        dl->AddRect(p, ImVec2{p.x + size.x, p.y + size.y},
                    to_u32(mix_color(cfg.accent_muted, cfg.accent_hover, hov), content_alpha),
                    5.0f, 0, 1.0f);
        draw_text_centered(label, ImVec2{p.x + size.x * 0.5f, p.y + size.y * 0.5f}, 12.5f,
                           mix_color(cfg.text, cfg.accent_hover, hov * 0.5f), content_alpha);
        return clicked;
    }

    bool input_text_dark(const char* id, const char* label, std::string& value,
                         std::size_t max_len) {
        const ImVec2 row = row_pos();
        const float width = card_w - 32.0f;
        draw_text(label, ImVec2{row.x, row.y + 7.0f}, 13.0f, cfg.text_secondary, content_alpha);
        char buf[64] = {};
        const std::size_t copy_len = std::min(value.size(), sizeof(buf) - 1);
        std::memcpy(buf, value.data(), copy_len);
        buf[copy_len] = '\0';
        ImGui::SetCursorScreenPos(ImVec2{row.x + width - 200.0f, row.y + 2.0f});
        ImGui::SetNextItemWidth(200.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2{6.0f, 4.0f});
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(11, 11, 14, 255));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(25, 10, 14, 255));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(40, 12, 18, 255));
        ImGui::PushStyleColor(ImGuiCol_Border, to_u32(cfg.border));
        ImGui::PushStyleColor(ImGuiCol_Text, to_u32(cfg.text));
        const bool changed = ImGui::InputText(id, buf, sizeof(buf),
                                              ImGuiInputTextFlags_AutoSelectAll);
        ImGui::PopStyleColor(5);
        ImGui::PopStyleVar(2);
        if (changed) {
            value.assign(buf, std::min(std::strlen(buf), max_len));
            dirty = true;
        }
        return changed;
    }

    // -----------------------------------------------------------------------
    // Content tabs
    // -----------------------------------------------------------------------
    void tab_esp() {
        begin_card("// ESP // MAIN", 7);
        toggle("esp_enabled", "ESP Enabled", &cfg.esp_enabled);
        checkbox("esp_boxes", "Boxes", &cfg.boxes);
        checkbox("esp_names", "Player names", &cfg.names);
        checkbox("esp_health", "Health bars", &cfg.health);
        checkbox("esp_team", "Team check", &cfg.team_check);
        checkbox("esp_skeleton", "Skeleton", &cfg.skeleton);
        checkbox("esp_snaplines", "Snaplines", &cfg.snaplines);
        end_card();

        begin_card("// ESP // TARGETING", 4);
        slider("esp_fov", "Field of view", &cfg.fov, 1.0f, 180.0f, "%.0f");
        slider("esp_dist", "Max distance", &cfg.max_distance, 10.0f, 2000.0f, "%.0f");
        static const char* const kBoxStyles[] = {"Full box", "Corner box", "Dashed", "Gradient"};
        combo("esp_box_style", "Box style", &cfg.box_style, kBoxStyles, 4);
        color_picker("esp_box_color", "Box color", cfg.box_color);
        end_card();
    }

    void tab_visual() {
        begin_card("// THEME // ACCENT", 4);
        color_picker("vis_accent", "Accent color", cfg.accent);
        slider("vis_glow", "Glow intensity", &cfg.glow_intensity, 0.0f, 1.0f, "%.2f");
        slider("vis_opacity", "Window opacity", &cfg.window_opacity, 0.25f, 1.0f, "%.2f");
        slider("vis_radius", "Corner radius", &cfg.corner_radius, 0.0f, 24.0f, "%.0f");
        end_card();

        begin_card("// THEME // SCREEN", 5);
        toggle("vis_scanlines", "CRT scanlines", &cfg.scanlines);
        slider("vis_scan_alpha", "Scanline opacity", &cfg.scanline_opacity, 0.0f, 0.35f, "%.2f");
        checkbox("vis_vignette", "Vignette", &cfg.vignette);
        checkbox("vis_noise", "Film noise", &cfg.noise);
        slider("vis_anim", "Animation speed", &cfg.animation_speed, 0.2f, 3.0f, "%.2f");
        end_card();
    }

    void tab_combat() {
        begin_card("// COMBAT // ASSIST", 4);
        slider("cbt_fov", "Aim FOV", &cfg.fov, 1.0f, 180.0f, "%.0f");
        slider("cbt_smooth", "Smoothing", &cfg.smoothing, 0.0f, 100.0f, "%.0f");
        checkbox("cbt_visible", "Visible check", &cfg.visible_check);
        checkbox("cbt_team", "Team check", &cfg.team_check);
        end_card();

        begin_card("// COMBAT // KEYS", 2);
        keybind("cbt_key_menu", "Toggle menu key", &cfg.menu_key);
        keybind("cbt_key_close", "Close menu key", &cfg.close_key);
        end_card();
    }

    void tab_misc() {
        begin_card("// MISC // OVERLAY", 5);
        checkbox("misc_fps", "Show FPS counter", &cfg.show_fps);
        checkbox("misc_stream", "Stream proof (hide on OBS)", &cfg.stream_proof);
        static const char* const kWeaponModes[] = {"Text", "Icon"};
        combo("misc_weapon", "Weapon display", &cfg.weapon_mode, kWeaponModes, 2);
        keybind("misc_key_menu", "Menu hotkey", &cfg.menu_key);
        keybind("misc_key_close", "Close hotkey", &cfg.close_key);
        end_card();
    }

    void tab_config() {
        begin_card("// CONFIG // PROFILE", 2);
        input_text_dark("cfg_name", "Profile name", cfg.profile_name, 24);
        draw_text("Status", ImVec2{card_x + 16.0f, card_y + 40.0f + 30.0f + 7.0f}, 13.0f,
                  cfg.text_secondary, content_alpha);
        draw_text("connected", ImVec2{card_x + card_w - 110.0f,
                                      card_y + 40.0f + 30.0f + 7.0f},
                  13.0f, cfg.online, content_alpha);
        ++row_index;
        end_card();

        begin_card("// CONFIG // STORAGE", 2);
        const ImVec2 row_expect = ImGui::GetCursorScreenPos();
        (void)row_expect;
        // Two buttons placed manually inside the card.
        const ImVec2 bp{card_x + 16.0f, card_y + 46.0f};
        ImGui::SetCursorScreenPos(bp);
        if (button_dark("cfg_save", "SAVE CONFIG", 150.0f, true)) {
            save_now();
        }
        ImGui::SetCursorScreenPos(ImVec2{card_x + 178.0f, card_y + 46.0f});
        if (button_dark("cfg_load", "LOAD CONFIG", 150.0f, false)) {
            if (load_config_file(config_path, cfg)) { previous_tab = cfg.active_tab; content_fade = 0.0f; }
        }
        ImGui::SetCursorScreenPos(ImVec2{card_x + 340.0f, card_y + 46.0f});
        if (button_dark("cfg_reset", "RESET THEME", 150.0f, false)) {
            const std::string keep_name = cfg.profile_name;
            const std::string keep_version = cfg.version;
            const float keep_x = cfg.window_x;
            const float keep_y = cfg.window_y;
            const float keep_w = cfg.window_width;
            const float keep_h = cfg.window_height;
            const int keep_tab = cfg.active_tab;
            const ImGuiKey keep_menu = cfg.menu_key;
            const ImGuiKey keep_close = cfg.close_key;
            cfg = Config{};
            cfg.profile_name = keep_name;
            cfg.version = keep_version;
            cfg.window_x = keep_x;
            cfg.window_y = keep_y;
            cfg.window_width = keep_w;
            cfg.window_height = keep_h;
            cfg.active_tab = keep_tab;
            cfg.menu_key = keep_menu;
            cfg.close_key = keep_close;
            previous_tab = keep_tab;
            dirty = true;
            save_now();
        }
        // Second row: config path preview.
        const std::string path_line = "path: " + config_path;
        draw_text(path_line, ImVec2{card_x + 16.0f, card_y + 40.0f + 30.0f + 8.0f}, 11.0f,
                  cfg.text_secondary, content_alpha);
        row_index += 1;
        end_card();
    }

    // -----------------------------------------------------------------------
    // Window input handling (resize, drag, hotkeys)
    // -----------------------------------------------------------------------
    static int zone_at(const Rect& r, const ImVec2& m, bool enabled) {
        if (!enabled) return 0;
        const float g = kResizeGrip;
        if (m.x < r.x - g || m.y < r.y - g || m.x > r.x + r.w + g || m.y > r.y + r.h + g) {
            return 0;
        }
        int zone = 0;
        if (m.x <= r.x + g) zone |= 1;
        if (m.x >= r.x + r.w - g) zone |= 2;
        if (m.y <= r.y + g) zone |= 4;
        if (m.y >= r.y + r.h - g) zone |= 8;
        return zone;
    }

    static void cursor_for_zone(int zone) {
        if (zone == 1 || zone == 2) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        } else if (zone == 4 || zone == 8) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        } else if (zone == (1 | 4) || zone == (2 | 8)) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNWSE);
        } else if (zone == (2 | 4) || zone == (1 | 8)) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNESW);
        }
    }

    bool save_now() const { return save_config_file(config_path, cfg); }

    void save_geometry() {
        dirty_at = 0.0;
        if (save_now()) dirty = false;
    }

    void handle_input(const ImVec2& display, float dt) {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const bool visible_done = open && appear >= 1.0f;
        const bool enabled = visible_done && !minimized;
        Rect r{cfg.window_x, cfg.window_y, cfg.window_width, cfg.window_height};

        // Clamp restored geometry inside the viewport.
        const float max_x = std::max(0.0f, display.x - kMinWindowW);
        const float max_y = std::max(0.0f, display.y - kMinWindowH);
        cfg.window_x = clampf(cfg.window_x, 0.0f, max_x);
        cfg.window_y = clampf(cfg.window_y, 0.0f, max_y);
        cfg.window_width = clampf(cfg.window_width, kMinWindowW, std::max(kMinWindowW, display.x));
        cfg.window_height =
            clampf(cfg.window_height, kMinWindowH, std::max(kMinWindowH, display.y));
        r = Rect{cfg.window_x, cfg.window_y, cfg.window_width, cfg.window_height};

        if (!resizing && !dragging) {
            hover_zone = zone_at(r, mouse, enabled);
            if (hover_zone != 0 && !ImGui::IsAnyItemActive()) {
                cursor_for_zone(hover_zone);
            }
        }

        if (enabled && !resizing && !dragging && hover_zone != 0 &&
            ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            resizing = true;
            resize_zone = hover_zone;
            resize_mouse0 = mouse;
            resize_rect0 = r;
        }
        if (resizing) {
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                resizing = false;
                save_geometry();
            } else {
                const float dx = mouse.x - resize_mouse0.x;
                const float dy = mouse.y - resize_mouse0.y;
                const int z = resize_zone;
                float nx = resize_rect0.x;
                float ny = resize_rect0.y;
                float nw = resize_rect0.w;
                float nh = resize_rect0.h;
                if (z & 1) nw = resize_rect0.w - dx;
                if (z & 2) nw = resize_rect0.w + dx;
                if (z & 4) nh = resize_rect0.h - dy;
                if (z & 8) nh = resize_rect0.h + dy;
                nw = clampf(nw, kMinWindowW, std::max(kMinWindowW, display.x));
                nh = clampf(nh, kMinWindowH, std::max(kMinWindowH, display.y));
                if (z & 1) nx = resize_rect0.x + resize_rect0.w - nw;
                if (z & 4) ny = resize_rect0.y + resize_rect0.h - nh;
                nx = clampf(nx, 0.0f, std::max(0.0f, display.x - nw));
                ny = clampf(ny, 0.0f, std::max(0.0f, display.y - nh));
                cfg.window_x = nx;
                cfg.window_y = ny;
                cfg.window_width = nw;
                cfg.window_height = nh;
                cursor_for_zone(resize_zone);
            }
        }

        // Header drag (exclude header buttons).
        const float close_x = r.x + r.w - 36.0f;
        const float min_x = close_x - 34.0f;
        const float panic_x = min_x - 92.0f;
        const bool on_header_button =
            (mouse.x >= panic_x && mouse.x <= r.x + r.w) && mouse.y >= r.y &&
            mouse.y <= r.y + kHeaderHeight;
        const bool header_h = minimized ? kHeaderHeight + 10.0f : kHeaderHeight;
        const bool on_header_min =
            mouse.x >= r.x && mouse.x <= r.x + r.w && mouse.y >= r.y &&
            mouse.y <= r.y + header_h;
        if (visible_done && !resizing && !dragging && on_header_min && !on_header_button &&
            ImGui::IsMouseClicked(ImGuiMouseButton_Left) && hover_zone == 0) {
            dragging = true;
            drag_mouse0 = mouse;
            drag_x0 = cfg.window_x;
            drag_y0 = cfg.window_y;
        }
        if (dragging) {
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                dragging = false;
                save_geometry();
            } else {
                const float dx = mouse.x - drag_mouse0.x;
                const float dy = mouse.y - drag_mouse0.y;
                cfg.window_x = clampf(drag_x0 + dx, 0.0f,
                                      std::max(0.0f, display.x - cfg.window_width));
                cfg.window_y = clampf(drag_y0 + dy, 0.0f,
                                      std::max(0.0f, display.y - cfg.window_height));
            }
        }

        // Global hotkeys (not while typing or waiting for a keybind).
        const bool text_busy = editing_slider != 0 || waiting_keybind != 0 ||
                               ImGui::GetIO().WantTextInput;
        if (!text_busy) {
            if (ImGui::IsKeyPressed(cfg.menu_key, false)) {
                set_open(!open);
            }
            if (open && ImGui::IsKeyPressed(cfg.close_key, false)) {
                set_open(false);
            }
        }
        (void)dt;
    }

    // -----------------------------------------------------------------------
    // Chrome drawing
    // -----------------------------------------------------------------------
    void draw_chrome(const ImVec2& wp, const ImVec2& ws, bool draw_body) {
        dl = ImGui::GetWindowDrawList();
        const float alpha_mul = alpha * clamp01(cfg.window_opacity);
        const float radius = cfg.corner_radius;
        const ImVec2 wmax{wp.x + ws.x, wp.y + ws.y};

        // Outer neon glow (drawn outside the window bounds).
        if (cfg.glow_intensity > 0.01f) {
            dl->PushClipRect(ImVec2{wp.x - 28.0f, wp.y - 28.0f},
                             ImVec2{wmax.x + 28.0f, wmax.y + 28.0f}, false);
            for (int i = 6; i >= 1; --i) {
                const float e = static_cast<float>(i) * 2.0f;
                dl->AddRect(ImVec2{wp.x - e, wp.y - e}, ImVec2{wmax.x + e, wmax.y + e},
                            to_u32(cfg.accent, 0.035f * cfg.glow_intensity * alpha_mul),
                            radius + e, 0, 2.0f);
            }
            dl->PopClipRect();
        }
        // Base fill + rounded vertical gradient (pixel strips respect corner radius).
        dl->AddRectFilled(wp, wmax, to_u32(cfg.window_bg, alpha_mul), radius);
        const float grad_h = std::max(1.0f, ws.y);
        const float r = std::min(radius, std::min(ws.x, ws.y) * 0.5f);
        for (float y = wp.y; y < wmax.y; y += 2.0f) {
            const float tgrad = clamp01((y - wp.y) / grad_h);
            Color rowc = mix_color(cfg.bg_top, cfg.bg_bottom, tgrad);
            float inset = 0.0f;
            if (r > 0.5f) {
                if (y < wp.y + r) {
                    const float d = (wp.y + r) - y;
                    inset = r - std::sqrt(std::max(0.0f, r * r - d * d));
                } else if (y > wmax.y - r - 2.0f) {
                    const float d = y + 2.0f - (wmax.y - r);
                    if (d > 0.0f) inset = r - std::sqrt(std::max(0.0f, r * r - d * d));
                }
            }
            rowc.a = clamp01(rowc.a * alpha_mul);
            const float y2 = std::min(wmax.y, y + 2.0f);
            if (y2 > wp.y + r && y < wmax.y - r) inset = 0.0f;
            dl->AddRectFilled(ImVec2{wp.x + inset, y}, ImVec2{wmax.x - inset, y2},
                              to_u32(rowc), 0.0f);
        }
        // Rounded horizontal inset at row y (keeps effects inside the rounded silhouette).
        auto row_inset = [&](float y) -> float {
            if (r <= 0.5f) return 0.0f;
            if (y < wp.y + r) {
                const float d = (wp.y + r) - y;
                return r - std::sqrt(std::max(0.0f, r * r - d * d));
            }
            if (y > wmax.y - r) {
                const float d = y - (wmax.y - r);
                return r - std::sqrt(std::max(0.0f, r * r - d * d));
            }
            return 0.0f;
        };
        // Inner scanlines (clipped to the rounded corners).
        if (cfg.scanlines && cfg.scanline_opacity > 0.001f) {
            const ImU32 sc = IM_COL32(160, 160, 176,
                                      static_cast<int>(std::lround(cfg.scanline_opacity * 255.0f *
                                                                   alpha_mul)));
            for (float y = wp.y; y < wmax.y; y += 3.0f) {
                const float inset = row_inset(y + 0.5f);
                if (wmax.x - inset > wp.x + inset) {
                    dl->AddLine(ImVec2{wp.x + inset, y}, ImVec2{wmax.x - inset, y}, sc, 1.0f);
                }
            }
        }
        // Noise (only inside the rounded silhouette).
        if (cfg.noise) {
            uint32_t seed = static_cast<uint32_t>(ImGui::GetTime() * 1000.0) * 2654435761u;
            for (int i = 0; i < 90; ++i) {
                seed = seed * 1664525u + 1013904223u;
                const float nx = wp.x + static_cast<float>(seed % 10000u) / 10000.0f * ws.x;
                seed = seed * 1664525u + 1013904223u;
                const float ny = wp.y + static_cast<float>(seed % 10000u) / 10000.0f * ws.y;
                const float inset = row_inset(ny);
                if (nx < wp.x + inset + 1.0f || nx > wmax.x - inset - 2.0f) continue;
                dl->AddRectFilled(ImVec2{nx, ny}, ImVec2{nx + 1.0f, ny + 1.0f},
                                  IM_COL32(200, 200, 210, static_cast<int>(7.0f * alpha_mul)));
            }
        }
        // Vignette: inner rounded edge shadows (no square strips leaking into corners).
        if (cfg.vignette && r > 0.5f) {
            const float a0 = clamp01(alpha_mul) * 0.22f;
            for (int i = 1; i <= 5; ++i) {
                const float inset = static_cast<float>(i) * 2.0f;
                const float a = a0 * (1.0f - static_cast<float>(i) / 6.0f);
                dl->AddRect(ImVec2{wp.x + inset, wp.y + inset},
                            ImVec2{wmax.x - inset, wmax.y - inset},
                            IM_COL32(0, 0, 0, static_cast<int>(std::lround(a * 255.0f))),
                            std::max(0.0f, r - inset * 0.6f), 0, 3.0f);
            }
        }
        // Outer border.
        dl->AddRect(wp, wmax, to_u32(cfg.border, alpha_mul), radius, 0, 1.5f);
        dl->AddRect(ImVec2{wp.x + 1.0f, wp.y + 1.0f}, ImVec2{wmax.x - 1.0f, wmax.y - 1.0f},
                    to_u32(cfg.accent, 0.08f * alpha_mul), radius, 0, 1.0f);

        if (!draw_body) return;

        // Header separator.
        dl->AddLine(ImVec2{wp.x + 1.0f, wp.y + kHeaderHeight},
                    ImVec2{wmax.x - 1.0f, wp.y + kHeaderHeight},
                    to_u32(cfg.separator, alpha_mul), 1.0f);
        // Footer separator.
        dl->AddLine(ImVec2{wp.x + 1.0f, wmax.y - kFooterHeight},
                    ImVec2{wmax.x - 1.0f, wmax.y - kFooterHeight},
                    to_u32(cfg.separator, alpha_mul), 1.0f);
        // Sidebar background + separator.
        const float sb_x = wp.x + kSidebarWidth;
        const float sb_top = wp.y + kHeaderHeight + 1.0f;
        const float sb_bottom = wmax.y - kFooterHeight - 1.0f;
        dl->AddRectFilledMultiColor(ImVec2{wp.x + 1.0f, sb_top}, ImVec2{sb_x, sb_bottom},
                                    IM_COL32(10, 10, 16, static_cast<int>(210.0f * alpha_mul)),
                                    IM_COL32(10, 10, 16, static_cast<int>(210.0f * alpha_mul)),
                                    IM_COL32(6, 6, 10, static_cast<int>(210.0f * alpha_mul)),
                                    IM_COL32(6, 6, 10, static_cast<int>(210.0f * alpha_mul)));
        dl->AddLine(ImVec2{sb_x, sb_top}, ImVec2{sb_x, sb_bottom},
                    to_u32(cfg.separator, alpha_mul), 1.0f);
    }

    void draw_sidebar_icon(int tab, ImVec2 c, const Color& color, float a) {
        const ImU32 col = to_u32(color, a);
        switch (tab) {
            case 0: // ESP: box + center dot
                dl->AddRect(ImVec2{c.x - 7.0f, c.y - 7.0f}, ImVec2{c.x + 7.0f, c.y + 7.0f}, col,
                            1.0f, 0, 1.5f);
                dl->AddCircleFilled(c, 2.0f, col);
                break;
            case 1: { // VISUAL: eye
                dl->AddLine(ImVec2{c.x - 9.0f, c.y}, ImVec2{c.x, c.y - 5.0f}, col, 1.5f);
                dl->AddLine(ImVec2{c.x, c.y - 5.0f}, ImVec2{c.x + 9.0f, c.y}, col, 1.5f);
                dl->AddLine(ImVec2{c.x + 9.0f, c.y}, ImVec2{c.x, c.y + 5.0f}, col, 1.5f);
                dl->AddLine(ImVec2{c.x, c.y + 5.0f}, ImVec2{c.x - 9.0f, c.y}, col, 1.5f);
                dl->AddCircleFilled(c, 2.5f, col);
                break;
            }
            case 2: // COMBAT: crosshair
                dl->AddCircle(c, 7.0f, col, 20, 1.5f);
                dl->AddLine(ImVec2{c.x - 10.0f, c.y}, ImVec2{c.x - 4.0f, c.y}, col, 1.5f);
                dl->AddLine(ImVec2{c.x + 4.0f, c.y}, ImVec2{c.x + 10.0f, c.y}, col, 1.5f);
                dl->AddLine(ImVec2{c.x, c.y - 10.0f}, ImVec2{c.x, c.y - 4.0f}, col, 1.5f);
                dl->AddLine(ImVec2{c.x, c.y + 4.0f}, ImVec2{c.x, c.y + 10.0f}, col, 1.5f);
                break;
            case 3: // MISC: sliders
                dl->AddLine(ImVec2{c.x - 8.0f, c.y - 5.0f}, ImVec2{c.x + 8.0f, c.y - 5.0f}, col,
                            1.5f);
                dl->AddCircleFilled(ImVec2{c.x - 2.0f, c.y - 5.0f}, 2.0f, col);
                dl->AddLine(ImVec2{c.x - 8.0f, c.y + 1.0f}, ImVec2{c.x + 8.0f, c.y + 1.0f}, col,
                            1.5f);
                dl->AddCircleFilled(ImVec2{c.x + 4.0f, c.y + 1.0f}, 2.0f, col);
                dl->AddLine(ImVec2{c.x - 8.0f, c.y + 7.0f}, ImVec2{c.x + 8.0f, c.y + 7.0f}, col,
                            1.5f);
                dl->AddCircleFilled(ImVec2{c.x - 4.0f, c.y + 7.0f}, 2.0f, col);
                break;
            default: // CONFIG: gear
                dl->AddCircle(c, 5.0f, col, 16, 1.5f);
                for (int i = 0; i < 8; ++i) {
                    const float ang = static_cast<float>(i) * 6.283185307179586f / 8.0f;
                    dl->AddLine(ImVec2{c.x + std::cos(ang) * 6.0f, c.y + std::sin(ang) * 6.0f},
                                ImVec2{c.x + std::cos(ang) * 9.0f, c.y + std::sin(ang) * 9.0f},
                                col, 1.5f);
                }
                break;
        }
    }

    // -----------------------------------------------------------------------
    // Main render
    // -----------------------------------------------------------------------
    void render() {
        if (ImGui::GetCurrentContext() == nullptr) return;
        const ImGuiIO& io = ImGui::GetIO();
        const double wall = std::chrono::duration<double>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count();
        float dt = last_wall > 0.0 ? static_cast<float>(std::min(0.1, wall - last_wall))
                                   : io.DeltaTime;
        dt = std::max(0.0f, std::min(dt, 0.1f));
        last_wall = wall;
        anim_time += dt;

        const ImVec2 display = io.DisplaySize;
        if (display.x <= 1.0f || display.y <= 1.0f) return;

        // Hotkeys and resize/drag handling run even when the menu is closed,
        // so the bound menu key can reopen it.
        handle_input(display, dt);

        if (!open) return;
        if (appear <= 0.0f) appear = 0.0001f;
        const float speed = std::max(0.2f, cfg.animation_speed);
        appear = std::min(1.0f, appear + dt / (0.18f / speed));
        const float ease = ease_out_cubic(appear);
        alpha = appear;

        const ImVec2 base_pos{cfg.window_x, cfg.window_y};
        ImVec2 base_size{cfg.window_width, cfg.window_height};
        if (minimized) base_size.y = kHeaderHeight + 10.0f;
        const float scale = 0.96f + 0.04f * ease;
        const ImVec2 center{base_pos.x + base_size.x * 0.5f, base_pos.y + base_size.y * 0.5f};
        ImVec2 size{base_size.x * scale, base_size.y * scale};
        ImVec2 pos{center.x - size.x * 0.5f, center.y - size.y * 0.5f};

        // Tab fade / slide animation.
        if (cfg.active_tab != previous_tab) {
            previous_tab = cfg.active_tab;
            content_fade = 0.0f;
        }
        content_fade = std::min(1.0f, content_fade + dt / (0.16f / speed));
        const float tab_ease = ease_out_cubic(content_fade);

        ImGui::SetNextWindowPos(pos);
        ImGui::SetNextWindowSize(size);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{0.0f, 0.0f});
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2{0.0f, 0.0f});
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(0, 0, 0, 0));
        const ImGuiWindowFlags flags =
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar |
            ImGuiWindowFlags_NoScrollWithMouse;

        if (ImGui::Begin("##x3d_menu", nullptr, flags)) {
            const ImVec2 wp = ImGui::GetWindowPos();
            const ImVec2 ws = ImGui::GetWindowSize();
            dl = ImGui::GetWindowDrawList();
            draw_chrome(wp, ws, !minimized);

            // Resize edge/corner hover highlight.
            int highlight = resizing ? resize_zone : hover_zone;
            if (highlight != 0 && cfg.glow_intensity > 0.01f) {
                const ImVec2 wmax{wp.x + ws.x, wp.y + ws.y};
                for (int pass = 2; pass >= 0; --pass) {
                    const float grow = static_cast<float>(pass) * 2.0f;
                    const ImU32 col = to_u32(cfg.accent, (pass == 0 ? 0.9f : 0.2f) * alpha);
                    if (highlight & 1) {
                        dl->AddLine(ImVec2{wp.x - grow, wp.y}, ImVec2{wp.x - grow, wmax.y}, col,
                                    pass == 0 ? 2.0f : 3.0f);
                    }
                    if (highlight & 2) {
                        dl->AddLine(ImVec2{wmax.x + grow, wp.y},
                                    ImVec2{wmax.x + grow, wmax.y}, col,
                                    pass == 0 ? 2.0f : 3.0f);
                    }
                    if (highlight & 4) {
                        dl->AddLine(ImVec2{wp.x, wp.y - grow}, ImVec2{wmax.x, wp.y - grow}, col,
                                    pass == 0 ? 2.0f : 3.0f);
                    }
                    if (highlight & 8) {
                        dl->AddLine(ImVec2{wp.x, wmax.y + grow},
                                    ImVec2{wmax.x, wmax.y + grow}, col,
                                    pass == 0 ? 2.0f : 3.0f);
                    }
                }
            }

            // Header logo / version / status.
            const float logo_size = 21.0f;
            const std::string logo = "x3d";
            draw_text_glow(logo, ImVec2{wp.x + 18.0f, wp.y + 10.0f}, logo_size, cfg.accent,
                           alpha, cfg.glow_intensity * 1.4f);
            const ImVec2 logo_sz = text_size(logo, logo_size);
            const float badge_x = wp.x + 18.0f + logo_sz.x + 10.0f;
            const std::string ver = cfg.version.empty() ? std::string("v0.0.0") : cfg.version;
            const ImVec2 ver_sz = text_size(ver, 10.5f);
            const ImVec2 badge_min{badge_x, wp.y + 14.0f};
            const ImVec2 badge_max{badge_x + ver_sz.x + 14.0f, wp.y + 30.0f};
            dl->AddRectFilled(badge_min, badge_max, to_u32(cfg.accent_muted, alpha * 0.28f), 4.0f);
            dl->AddRect(badge_min, badge_max, to_u32(cfg.accent_muted, alpha), 4.0f, 0, 1.0f);
            draw_text(ver, ImVec2{badge_min.x + 7.0f, badge_min.y + 3.0f}, 10.5f,
                      cfg.accent_hover, alpha);
            // Status.
            const float status_x = badge_max.x + 16.0f;
            const std::string st = "STATUS // connected";
            draw_text(st, ImVec2{status_x + 12.0f, wp.y + 15.0f}, 11.5f, cfg.text_secondary,
                      alpha);
            const float pulse = 0.55f + 0.45f * std::sin(anim_time * 3.2f * speed);
            const ImVec2 dot{status_x + 4.0f, wp.y + 22.0f};
            dl->AddCircleFilled(dot, 4.5f, to_u32(cfg.online, 0.16f * alpha), 16);
            dl->AddCircleFilled(dot, 2.8f, to_u32(cfg.online, alpha * (0.55f + 0.45f * pulse)),
                                16);

            // Header buttons.
            const ImVec2 wmax{wp.x + ws.x, wp.y + ws.y};
            const Rect close_r{wp.x + ws.x - 34.0f, wp.y + 8.0f, 26.0f, 26.0f};
            const Rect min_r{close_r.x - 32.0f, wp.y + 8.0f, 26.0f, 26.0f};
            const Rect panic_r{min_r.x - 88.0f, wp.y + 9.0f, 80.0f, 24.0f};
            // PANIC capsule.
            ImGui::SetCursorScreenPos(ImVec2{panic_r.x, panic_r.y});
            ImGui::InvisibleButton("##panic", ImVec2{panic_r.w, panic_r.h});
            const bool panic_hover = ImGui::IsItemHovered();
            const bool panic_click = ImGui::IsItemClicked();
            if (panic_hover) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            const float phov = smooth(ImGui::GetID("##panic_anim"), panic_hover ? 1.0f : 0.0f, 12.0f);
            const ImVec2 pmin{panic_r.x, panic_r.y};
            const ImVec2 pmax{panic_r.x + panic_r.w, panic_r.y + panic_r.h};
            if (cfg.glow_intensity > 0.01f) {
                const float pglow = 0.55f + 0.25f * std::sin(anim_time * 2.8f * speed);
                dl->AddRect(ImVec2{pmin.x - 3.0f, pmin.y - 3.0f},
                            ImVec2{pmax.x + 3.0f, pmax.y + 3.0f},
                            to_u32(cfg.accent, 0.18f * cfg.glow_intensity * alpha * (0.6f + 0.4f * pglow)),
                            12.0f, 0, 3.0f);
            }
            dl->AddRectFilled(pmin, pmax,
                              to_u32(mix_color(cfg.accent_muted, cfg.accent, 0.55f + 0.45f * phov),
                                     alpha),
                              12.0f);
            dl->AddRect(pmin, pmax, to_u32(cfg.accent_hover, alpha), 12.0f, 0, 1.2f);
            draw_text_centered("PANIC", ImVec2{pmin.x + panic_r.w * 0.5f, pmin.y + 11.5f},
                               11.5f, cfg.text, alpha);
            if (panic_click) {
                panic_requested = true;
                open = false;
                save_geometry();
                if (panic_callback) {
                    try {
                        panic_callback();
                    } catch (...) {
                    }
                }
            }
            // Minimize button.
            ImGui::SetCursorScreenPos(ImVec2{min_r.x, min_r.y});
            ImGui::InvisibleButton("##minimize", ImVec2{min_r.w, min_r.h});
            const bool min_hover = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked()) {
                minimized = !minimized;
                dirty = true;
            }
            if (min_hover) {
                dl->AddRectFilled(ImVec2{min_r.x, min_r.y},
                                  ImVec2{min_r.x + min_r.w, min_r.y + min_r.h},
                                  to_u32(cfg.accent_muted, alpha * 0.35f), 4.0f);
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }
            dl->AddLine(ImVec2{min_r.x + 7.0f, min_r.y + 14.0f},
                        ImVec2{min_r.x + min_r.w - 7.0f, min_r.y + 14.0f},
                        to_u32(min_hover ? cfg.accent_hover : cfg.text_secondary, alpha), 2.0f);
            // Close button.
            ImGui::SetCursorScreenPos(ImVec2{close_r.x, close_r.y});
            ImGui::InvisibleButton("##close", ImVec2{close_r.w, close_r.h});
            const bool close_hover = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked()) {
                set_open(false);
            }
            if (close_hover) {
                dl->AddRectFilled(ImVec2{close_r.x, close_r.y},
                                  ImVec2{close_r.x + close_r.w, close_r.y + close_r.h},
                                  to_u32(cfg.accent, alpha * 0.85f), 4.0f);
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }
            const ImU32 xcol = to_u32(close_hover ? Color{0.027f, 0.027f, 0.035f, 1.0f}
                                                  : cfg.text_secondary,
                                      alpha);
            dl->AddLine(ImVec2{close_r.x + 8.0f, close_r.y + 8.0f},
                        ImVec2{close_r.x + close_r.w - 8.0f, close_r.y + close_r.h - 8.0f},
                        xcol, 1.8f);
            dl->AddLine(ImVec2{close_r.x + close_r.w - 8.0f, close_r.y + 8.0f},
                        ImVec2{close_r.x + 8.0f, close_r.y + close_r.h - 8.0f}, xcol, 1.8f);

            if (!minimized) {
                // Sidebar tabs.
                const float tab_x = wp.x + 10.0f;
                const float tab_w = kSidebarWidth - 20.0f;
                const float tab_h = 38.0f;
                float tab_y = wp.y + kHeaderHeight + 14.0f;
                for (int i = 0; i < kTabCount; ++i) {
                    const Rect tr{tab_x, tab_y, tab_w, tab_h};
                    ImGui::SetCursorScreenPos(ImVec2{tr.x, tr.y});
                    ImGui::PushID(i);
                    ImGui::InvisibleButton("##tab", ImVec2{tab_w, tab_h});
                    const bool hovered = ImGui::IsItemHovered();
                    const bool clicked = ImGui::IsItemClicked();
                    if (hovered) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    ImGui::PopID();
                    const ImGuiID tid = ImGui::GetID("##tab_anim");
                    // Use a deterministic per-tab key rather than GetID inside popup.
                    const ImGuiID anim_key = static_cast<ImGuiID>(0x7ab000u + static_cast<unsigned>(i));
                    const float hov = smooth(anim_key, hovered ? 1.0f : 0.0f, 12.0f);
                    const float act = smooth(anim_key ^ 0x9e3779b9u, i == cfg.active_tab ? 1.0f : 0.0f, 14.0f);
                    (void)tid;
                    if (act > 0.01f) {
                        dl->AddRectFilledMultiColor(
                            ImVec2{tr.x, tr.y}, ImVec2{tr.x + tr.w, tr.y + tr.h},
                            to_u32(cfg.accent_muted, alpha * act * 0.35f),
                            to_u32(cfg.accent_muted, alpha * act * 0.03f),
                            to_u32(cfg.accent_muted, alpha * act * 0.03f),
                            to_u32(cfg.accent_muted, alpha * act * 0.35f));
                        if (cfg.glow_intensity > 0.01f) {
                            for (int g = 2; g >= 1; --g) {
                                dl->AddRectFilled(ImVec2{tr.x, tr.y},
                                                  ImVec2{tr.x + 3.0f + g * 2.0f, tr.y + tr.h},
                                                  to_u32(cfg.accent, 0.10f * cfg.glow_intensity * alpha * act),
                                                  1.0f);
                            }
                        }
                        dl->AddRectFilled(ImVec2{tr.x, tr.y}, ImVec2{tr.x + 3.0f, tr.y + tr.h},
                                          to_u32(cfg.accent, alpha), 1.0f);
                    } else if (hov > 0.01f) {
                        dl->AddRectFilled(ImVec2{tr.x, tr.y}, ImVec2{tr.x + tr.w, tr.y + tr.h},
                                          to_u32(cfg.accent_muted, alpha * hov * 0.12f), 4.0f);
                    }
                    const Color icon_col = mix_color(cfg.text_secondary,
                                                     i == cfg.active_tab ? cfg.accent_hover : cfg.accent_hover,
                                                     i == cfg.active_tab ? 1.0f : hov * 0.75f);
                    draw_sidebar_icon(i, ImVec2{tr.x + 22.0f, tr.y + tr.h * 0.5f}, icon_col, alpha);
                    const Color lab_col = i == cfg.active_tab
                                              ? cfg.text
                                              : mix_color(cfg.text_secondary, cfg.accent_hover, hov * 0.85f);
                    if (i == cfg.active_tab) {
                        draw_text_glow(kTabs[i], ImVec2{tr.x + 42.0f, tr.y + 11.0f}, 13.0f,
                                       lab_col, alpha, cfg.glow_intensity * 0.8f);
                    } else {
                        draw_text(kTabs[i], ImVec2{tr.x + 42.0f, tr.y + 11.0f}, 13.0f, lab_col,
                                  alpha);
                    }
                    if (clicked && cfg.active_tab != i) {
                        cfg.active_tab = i;
                        dirty = true;
                    }
                    tab_y += tab_h + 5.0f;
                }

                // Sidebar profile card.
                const float card_h = 58.0f;
                const ImVec2 pc_min{wp.x + 10.0f, wmax.y - kFooterHeight - card_h - 12.0f};
                const ImVec2 pc_max{wp.x + kSidebarWidth - 10.0f, pc_min.y + card_h};
                dl->AddRectFilled(pc_min, pc_max,
                                  to_u32(Color{0.028f, 0.028f, 0.038f, 1.0f}, alpha), 6.0f);
                dl->AddRect(pc_min, pc_max, to_u32(cfg.border, alpha), 6.0f, 0, 1.0f);
                const ImVec2 av_c{pc_min.x + 24.0f, pc_min.y + 29.0f};
                dl->AddCircleFilled(av_c, 15.0f, to_u32(cfg.accent_muted, alpha * 0.35f), 24);
                dl->AddCircle(av_c, 15.0f, to_u32(cfg.accent, alpha), 24, 1.2f);
                draw_text_centered("X3", av_c, 11.0f, cfg.accent_hover, alpha);
                const std::string nm = cfg.profile_name.empty() ? std::string("guest") : cfg.profile_name;
                draw_text(nm, ImVec2{pc_min.x + 48.0f, pc_min.y + 11.0f}, 12.5f, cfg.text, alpha);
                const float pdot = 0.55f + 0.45f * std::sin(anim_time * 3.2f * speed);
                dl->AddCircleFilled(ImVec2{pc_min.x + 52.0f, pc_min.y + 36.0f}, 2.5f,
                                    to_u32(cfg.online, alpha * (0.5f + 0.5f * pdot)), 12);
                draw_text("connected", ImVec2{pc_min.x + 59.0f, pc_min.y + 30.0f}, 10.5f,
                          cfg.text_secondary, alpha);
                draw_text(ver, ImVec2{pc_min.x + 48.0f, pc_min.y + 43.0f}, 9.5f,
                          cfg.text_disabled, alpha);

                // Footer hints.
                const std::string hint = key_name(cfg.menu_key) + " // menu   " +
                                         key_name(cfg.close_key) + " // close";
                draw_text(hint, ImVec2{wp.x + 16.0f, wmax.y - kFooterHeight + 7.0f}, 10.5f,
                          cfg.text_disabled, alpha);
                const std::string footer_right = "x3d://cs2 menu";
                const ImVec2 fr_sz = text_size(footer_right, 10.5f);
                draw_text(footer_right, ImVec2{wmax.x - 16.0f - fr_sz.x,
                                               wmax.y - kFooterHeight + 7.0f},
                          10.5f, cfg.accent_muted, alpha);

                // Right content area with scrollable child.
                const ImVec2 content_pos{wp.x + kSidebarWidth + 14.0f,
                                         wp.y + kHeaderHeight + 12.0f};
                const ImVec2 content_size{
                    std::max(100.0f, ws.x - kSidebarWidth - 28.0f),
                    std::max(80.0f, ws.y - kHeaderHeight - kFooterHeight - 24.0f)};
                ImGui::SetCursorScreenPos(content_pos);
                ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(0, 0, 0, 0));
                ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, IM_COL32(7, 7, 9, 180));
                ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, to_u32(cfg.accent_muted, alpha));
                ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, to_u32(cfg.accent, alpha));
                ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, to_u32(cfg.accent_hover, alpha));
                ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 7.0f);
                ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarRounding, 4.0f);
                ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha * tab_ease);
                content_alpha = alpha * tab_ease;
                const ImGuiWindowFlags child_flags =
                    ImGuiWindowFlags_AlwaysVerticalScrollbar | ImGuiWindowFlags_NoBackground;
                if (ImGui::BeginChild("##content", content_size, false, child_flags)) {
                    const float slide = (1.0f - tab_ease) * 10.0f;
                    ImGui::SetCursorPos(ImVec2{ImGui::GetCursorPosX(),
                                               ImGui::GetCursorPosY() + slide});
                    dl = ImGui::GetWindowDrawList();
                    switch (cfg.active_tab) {
                        case 0: tab_esp(); break;
                        case 1: tab_visual(); break;
                        case 2: tab_combat(); break;
                        case 3: tab_misc(); break;
                        default: tab_config(); break;
                    }
                }
                ImGui::EndChild();
                content_alpha = alpha;
                ImGui::PopStyleVar(3);
                ImGui::PopStyleColor(5);
            }
        }
        ImGui::End();
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(5);

        // Debounced auto-save for setting changes.
        if (dirty) {
            if (dirty_at <= 0.0) dirty_at = wall;
            if (wall - dirty_at >= 0.4) {
                save_now();
                dirty = false;
                dirty_at = 0.0;
            }
        }
    }

    void set_open(bool value) {
        if (open == value) return;
        open = value;
        if (open) {
            appear = 0.0f;
            content_fade = 1.0f;
        } else {
            editing_slider = 0;
            waiting_keybind = 0;
            resizing = false;
            dragging = false;
            dirty_at = 0.0;
            if (save_now()) dirty = false;
        }
    }
};

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
Menu::Menu() : impl_(std::make_unique<Impl>()) {}
Menu::~Menu() = default;
Menu::Menu(Menu&&) noexcept = default;
Menu& Menu::operator=(Menu&&) noexcept = default;

bool Menu::initialize(const std::string& config_path) {
    if (impl_->config_path.empty()) impl_->config_path = default_config_path();
    if (!config_path.empty()) impl_->config_path = config_path;
    if (!impl_->config_path.empty()) load_config(impl_->config_path);
    impl_->previous_tab = impl_->cfg.active_tab;
    impl_->appear = 0.0f;
    impl_->last_wall = 0.0;
    return true;
}

void Menu::shutdown() {
    if (!impl_) return;
    save_config(impl_->config_path);
}

void Menu::set_config_path(std::string path) { impl_->config_path = std::move(path); }
const std::string& Menu::config_path() const { return impl_->config_path; }
void Menu::set_font(ImFont* font) { impl_->font = font; }
void Menu::set_panic_callback(PanicCallback callback) {
    impl_->panic_callback = std::move(callback);
}
Config& Menu::config() { return impl_->cfg; }
const Config& Menu::config() const { return impl_->cfg; }
bool Menu::is_open() const { return impl_->open; }
void Menu::set_open(bool open) { impl_->set_open(open); }
bool Menu::panic_requested() const { return impl_->panic_requested; }
void Menu::consume_panic() { impl_->panic_requested = false; }

bool Menu::load_config(const std::string& path) {
    if (path.empty()) return false;
    Config loaded = impl_->cfg;
    if (!load_config_file(path, loaded)) return false;
    impl_->cfg = std::move(loaded);
    impl_->previous_tab = impl_->cfg.active_tab;
    return true;
}

bool Menu::save_config(const std::string& path) const {
    return save_config_file(path, impl_->cfg);
}

bool Menu::save_config() const { return save_config_file(impl_->config_path, impl_->cfg); }

void Menu::render() {
    if (impl_) impl_->render();
}

} // namespace x3d::ui
