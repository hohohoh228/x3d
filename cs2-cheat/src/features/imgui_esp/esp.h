#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

struct ImFont;

// Standalone read-only CS2 ESP module for ImGui (ImGui::GetBackgroundDrawList()).
// Dependencies: ImGui and nlohmann/json (single-header json.hpp). No game writes.
//
// Integration example:
//   x3d::esp::Esp esp;
//   esp.initialize(client_dll_base, "esp_config.json"); // loads JSON if present
//   esp.set_font(my_mono_font);                         // optional JetBrains/Consolas
//   // every frame, inside an ImGui frame:
//   esp.render(ImGui::GetIO().DisplaySize.x, ImGui::GetIO().DisplaySize.y);
//   // inside your menu window:
//   esp.render_settings_ui();
//
// Platform reads are isolated in esp.cpp: ReadProcessMemory on Windows and
// process_vm_readv on Linux. A host-provided read-only reader can be injected
// with Esp::set_reader().

namespace x3d::esp {

struct Color {
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;

    constexpr Color() = default;
    constexpr Color(float red, float green, float blue, float alpha = 1.0f)
        : r(red), g(green), b(blue), a(alpha) {}
};

enum class BoxStyle : int { Full = 0, Corner = 1, Dashed = 2, Gradient = 3 };
enum class BarPosition : int { Left = 0, Right = 1, Top = 2, Bottom = 3 };
enum class HealthColorMode : int { Dynamic = 0, Static = 1 };
enum class WeaponMode : int { Text = 0, Icon = 1 };
enum class DistanceFormat : int { Meters = 0, Feet = 1 };
enum class SnaplineOrigin : int { Bottom = 0, Center = 1 };
enum class GradientMode : int { None = 0, Vertical = 1, Horizontal = 2 };

// Runtime-updatable CS2 offsets. Defaults match cs2-dumper (client.dll,
// 2026-12-08) and can be overridden from JSON.
struct Offsets {
    std::uintptr_t dwEntityList = 0x27145B0;
    std::uintptr_t dwViewMatrix = 0x25643D0;
    std::uintptr_t dwLocalPlayerPawn = 0x255EAB8;
    std::uintptr_t m_iHealth = 0x34C;
    std::uintptr_t m_iTeamNum = 0x3E7;
    std::uintptr_t m_lifeState = 0x354;
    std::uintptr_t m_bDormant = 0x103;
    std::uintptr_t m_pGameSceneNode = 0x330;
    std::uintptr_t m_vecAbsOrigin = 0xC8;
    std::uintptr_t m_hPlayerPawn = 0x92C;
    std::uintptr_t m_iszPlayerName = 0x6FC;
    std::uintptr_t m_ArmorValue = 0x1F00;
    std::uintptr_t m_vecViewOffset = 0xF60;
    std::uintptr_t m_angEyeAngles = 0x3630;
    std::uintptr_t m_entitySpottedState = 0x1EB8;
    std::uintptr_t m_bSpotted = 0x8;
    std::uintptr_t m_pWeaponServices = 0x12F0;
    std::uintptr_t m_hActiveWeapon = 0x60;
    std::uintptr_t m_iItemDefinitionIndex = 0x1BA;
    std::uintptr_t m_modelState = 0x140;
    std::uintptr_t m_boneArray = 0x80;
    std::uintptr_t bone_stride = 0x20;
    int head_bone = 6; // requested head bone: 6 * 0x20
};

struct Config {
    // -----------------------------------------------------------------------
    // Master / filtering
    // -----------------------------------------------------------------------
    bool enabled = true;
    bool team_check = true;
    bool visible_check = false;
    bool dormant_check = true; // ignore dormant entities
    bool ignore_dead = true;
    float max_distance = 500.0f; // meters
    bool stream_proof = false;

    // -----------------------------------------------------------------------
    // Target colors (used when color_mode_team is enabled)
    // -----------------------------------------------------------------------
    Color enemy_color{1.0f, 0.102f, 0.102f, 1.0f};     // #FF1A1A
    Color teammate_color{1.0f, 0.420f, 0.420f, 1.0f};  // #FF6B6B
    Color visible_color{1.0f, 0.302f, 0.302f, 1.0f};   // #FF4D4D
    Color invisible_color{0.541f, 0.122f, 0.122f, 1.0f}; // #8A1F1F
    bool color_mode_team = false;
    float invisible_opacity_scale = 0.45f;

    // -----------------------------------------------------------------------
    // Box
    // -----------------------------------------------------------------------
    bool box_enabled = true;
    BoxStyle box_style = BoxStyle::Full;
    float box_thickness = 1.5f;
    float box_radius = 3.0f;
    float box_width_scale = 0.45f;
    Color box_color{1.0f, 0.102f, 0.102f, 1.0f};
    float box_opacity = 1.0f;
    float box_fill_opacity = 0.07f;
    bool box_outline = true;
    float box_corner_length = 0.25f; // fraction of min(width, height)
    float box_dash_length = 7.0f;
    float box_dash_gap = 4.0f;

    // -----------------------------------------------------------------------
    // Health bar
    // -----------------------------------------------------------------------
    bool health_enabled = true;
    BarPosition health_position = BarPosition::Left;
    float health_width = 4.0f;
    bool health_show_number = true;
    HealthColorMode health_color_mode = HealthColorMode::Dynamic;
    bool health_gradient = true;
    Color health_color{1.0f, 0.102f, 0.102f, 1.0f};
    float health_opacity = 1.0f;

    // -----------------------------------------------------------------------
    // Armor bar
    // -----------------------------------------------------------------------
    bool armor_enabled = true;
    float armor_width = 3.0f;
    bool armor_show_number = false;
    Color armor_color{0.302f, 0.765f, 1.0f, 1.0f}; // #4DC3FF
    float armor_opacity = 1.0f;

    // -----------------------------------------------------------------------
    // Name / text
    // -----------------------------------------------------------------------
    bool name_enabled = true;
    float name_font_size = 15.0f;
    Color name_color{1.0f, 1.0f, 1.0f, 1.0f};
    float name_opacity = 1.0f;
    bool text_shadow_enabled = true;
    float shadow_offset = 1.5f;
    Color shadow_color{0.0f, 0.0f, 0.0f, 0.85f};
    float shadow_opacity = 0.85f;
    bool text_outline = true;
    float text_outline_thickness = 1.0f;

    // -----------------------------------------------------------------------
    // Weapon
    // -----------------------------------------------------------------------
    bool weapon_enabled = true;
    WeaponMode weapon_mode = WeaponMode::Text;
    Color weapon_color{1.0f, 0.702f, 0.702f, 1.0f};
    float weapon_opacity = 1.0f;

    // -----------------------------------------------------------------------
    // Distance
    // -----------------------------------------------------------------------
    bool distance_enabled = true;
    DistanceFormat distance_format = DistanceFormat::Meters;
    Color distance_color{1.0f, 0.541f, 0.541f, 1.0f};
    float distance_opacity = 1.0f;

    // -----------------------------------------------------------------------
    // Skeleton
    // -----------------------------------------------------------------------
    bool skeleton_enabled = true;
    float skeleton_thickness = 1.5f;
    Color skeleton_color{1.0f, 0.231f, 0.188f, 1.0f};
    float skeleton_opacity = 1.0f;
    bool skeleton_joints = false;

    // -----------------------------------------------------------------------
    // Head circle
    // -----------------------------------------------------------------------
    bool head_circle_enabled = true;
    float head_circle_radius = 7.0f;
    float head_circle_thickness = 1.5f;
    Color head_circle_color{1.0f, 0.102f, 0.102f, 1.0f};
    float head_circle_opacity = 1.0f;

    // -----------------------------------------------------------------------
    // Snaplines
    // -----------------------------------------------------------------------
    bool snapline_enabled = false;
    SnaplineOrigin snapline_origin = SnaplineOrigin::Bottom;
    float snapline_thickness = 1.0f;
    Color snapline_color{1.0f, 0.102f, 0.102f, 1.0f};
    float snapline_opacity = 0.85f;

    // -----------------------------------------------------------------------
    // Off-screen arrows
    // -----------------------------------------------------------------------
    bool arrows_enabled = true;
    float arrows_size = 12.0f;
    bool arrows_show_distance = true;
    Color arrow_color{1.0f, 0.102f, 0.102f, 1.0f};
    float arrows_opacity = 1.0f;

    // -----------------------------------------------------------------------
    // View direction
    // -----------------------------------------------------------------------
    bool view_direction_enabled = false;
    float view_direction_length = 80.0f;
    Color view_direction_color{1.0f, 0.231f, 0.188f, 1.0f};
    float view_direction_opacity = 0.9f;

    // -----------------------------------------------------------------------
    // FOV circle
    // -----------------------------------------------------------------------
    bool fov_circle_enabled = false;
    float fov_circle_radius = 120.0f;
    float fov_circle_thickness = 1.5f;
    Color fov_circle_color{1.0f, 0.102f, 0.102f, 1.0f};
    float fov_circle_opacity = 0.9f;

    // -----------------------------------------------------------------------
    // Neon / glow
    // -----------------------------------------------------------------------
    bool glow_enabled = true;
    float glow_intensity = 70.0f; // 0..100
    int glow_layers = 10;         // 4..16
    float glow_spread = 4.0f;     // pixels
    float glow_pulse_speed = 1.2f;
    Color glow_color{1.0f, 0.102f, 0.102f, 1.0f};
    bool glow_inherit_color = true;
    bool glow_gradient = true;
    Color glow_accent_color{1.0f, 0.416f, 0.0f, 1.0f}; // red -> orange
    float glow_opacity = 0.85f;

    // -----------------------------------------------------------------------
    // Outline / gradient / CRT effects / animation
    // -----------------------------------------------------------------------
    Color outline_color{1.0f, 0.102f, 0.102f, 1.0f};
    float outline_thickness = 1.5f;
    GradientMode gradient_mode = GradientMode::Vertical;
    bool scanline_enabled = true;
    float scanline_opacity = 0.18f;
    bool pulse_on_damage = true;
    float pulse_duration = 0.3f; // seconds
    float fade_speed = 0.2f;     // seconds for full fade
    bool chromatic_aberration = false;
    float animation_speed = 1.0f;

    Offsets offsets;
};

class Esp {
public:
    using ReadMemoryFn = std::function<bool(std::uintptr_t, void*, std::size_t)>;

    Esp();
    ~Esp();
    Esp(Esp&&) noexcept;
    Esp& operator=(Esp&&) noexcept;
    Esp(const Esp&) = delete;
    Esp& operator=(const Esp&) = delete;

    // Optional host integration: point this at the cheat's existing safe memory
    // reader. When empty, the module uses its own read-only platform reader
    // (ReadProcessMemory on Windows, process_vm_readv on Linux).
    void set_reader(ReadMemoryFn reader);
    void set_font(ImFont* mono_font);
    void set_config_path(std::string path);
    const std::string& config_path() const;

    Config& config();
    const Config& config() const;

    // Loads config (if the file exists) and stores client.dll base address.
    bool initialize(std::uintptr_t client_base, const std::string& config_path = std::string());
    void shutdown();

    bool load_config(const std::string& path);
    bool save_config(const std::string& path) const;
    bool save_config() const;

    // Reads game state, updates per-entity animations and draws the ESP through
    // ImGui::GetBackgroundDrawList(). screen_w/screen_h <= 0 use ImGui display
    // size. delta_time <= 0 uses the internal clock.
    void render(float screen_w = 0.0f, float screen_h = 0.0f, float delta_time = -1.0f);

    // Draws the full VISUAL section inside the current ImGui window.
    void render_settings_ui();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace x3d::esp
