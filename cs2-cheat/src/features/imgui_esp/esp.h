#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

struct ImFont;

// Standalone internal CS2 ESP module for ImGui.
// Dependencies: ImGui, nlohmann/json. Read-only game access, draws through
// ImGui::GetBackgroundDrawList().
//
// Integration example (inside a Present hook, between NewFrame and Render):
//   x3d::esp::Esp esp;
//   esp.initialize(client_dll_base, "esp_config.json");
//   esp.set_font(mono_font); // optional
//   // every frame:
//   esp.render(ImGui::GetIO().DisplaySize.x, ImGui::GetIO().DisplaySize.y);
//   // inside the menu window:
//   esp.render_settings_ui();
//
// Visual style: compact X3D neon list (one row per function with a toggle
// and a gear button; settings animate open below the row) and a neon
// silhouette overlay for players.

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

enum class BoxStyle : int { Full = 0, Corner = 1 };
enum class HealthPosition : int { Bottom = 0, Top = 1, Left = 2, Right = 3 };
enum class HealthColorMode : int { Gradient = 0, Static = 1 };
enum class WeaponMode : int { Icon = 0, Text = 1 };
enum class DistanceFormat : int { Meters = 0, Feet = 1 };

enum class GroupId : int {
    General = 0,
    Box,
    Silhouette,
    Health,
    Name,
    Weapon,
    Distance,
    Skeleton,
    Count
};

constexpr std::size_t kGroupCount = static_cast<std::size_t>(GroupId::Count);

// Runtime-updatable CS2 offsets (cs2-dumper schema, client.dll).
struct Offsets {
    std::uintptr_t dwEntityList = 0x27145B0;
    std::uintptr_t dwViewMatrix = 0x25643D0;
    std::uintptr_t dwLocalPlayerPawn = 0x255EAB8;

    std::uintptr_t m_iHealth = 0x34C;
    std::uintptr_t m_iTeamNum = 0x3E7;
    std::uintptr_t m_iLifeState = 0x354;
    std::uintptr_t m_bDormant = 0x103;
    std::uintptr_t m_pGameSceneNode = 0x330;
    std::uintptr_t m_vecOrigin = 0xC8;          // CGameSceneNode::m_vecOrigin
    std::uintptr_t m_hPlayerPawn = 0x92C;
    std::uintptr_t m_iszPlayerName = 0x6FC;
    std::uintptr_t m_entitySpottedState = 0x1EB8;
    std::uintptr_t m_bSpotted = 0x8;
    std::uintptr_t m_pWeaponServices = 0x12F0;
    std::uintptr_t m_hActiveWeapon = 0x60;
    std::uintptr_t m_iItemDefinitionIndex = 0x1BA;
    std::uintptr_t m_modelState = 0x140;
    std::uintptr_t m_boneArray = 0x80;          // pointer stored at modelState + 0x80
    std::uintptr_t bone_stride = 0x20;
    int head_bone = 6;                          // head = 6 * 0x20
};

struct Config {
    // -----------------------------------------------------------------------
    // General
    // -----------------------------------------------------------------------
    bool enabled = true;
    bool team_check = false;
    bool visible_check = false;
    bool dormant_check = true;
    bool ignore_dead = true;
    float max_distance = 500.0f; // meters
    bool stream_proof = false;
    float invisible_opacity = 0.45f;
    Color accent_color{1.0f, 0.102f, 0.235f, 1.0f}; // #FF1A3C X3D accent

    // -----------------------------------------------------------------------
    // Box
    // -----------------------------------------------------------------------
    bool box_enabled = true;
    int box_style = static_cast<int>(BoxStyle::Full);
    float box_thickness = 1.5f;
    bool box_glow = true;
    float box_glow_strength = 0.70f;
    Color box_color{1.0f, 0.176f, 0.333f, 1.0f};        // #FF2D55 enemy pink/red
    Color box_target_color{0.776f, 1.0f, 0.0f, 1.0f};   // #C6FF00 lime target
    float box_opacity = 1.0f;

    // -----------------------------------------------------------------------
    // Silhouette
    // -----------------------------------------------------------------------
    bool silhouette_enabled = true;
    Color silhouette_enemy_color{1.0f, 0.0f, 0.251f, 1.0f};  // #FF0040
    float silhouette_enemy_alpha = 0.60f;                    // 50-70 %
    Color silhouette_team_color{0.0f, 1.0f, 0.0f, 1.0f};     // #00FF00
    float silhouette_team_alpha = 0.60f;
    bool silhouette_outline = true;
    float silhouette_outline_thickness = 3.5f; // 3-5 px
    float silhouette_outline_layers = 6.0f;    // glow layers
    Color silhouette_outline_color{0.690f, 0.149f, 1.0f, 1.0f}; // #B026FF
    float silhouette_outline_strength = 0.85f;

    // -----------------------------------------------------------------------
    // Health
    // -----------------------------------------------------------------------
    bool health_enabled = true;
    int health_position = static_cast<int>(HealthPosition::Bottom);
    float health_width = 4.0f; // bar thickness in px
    bool health_show_number = true;
    int health_color_mode = static_cast<int>(HealthColorMode::Gradient);
    Color health_color{1.0f, 0.102f, 0.235f, 1.0f};
    float health_opacity = 1.0f;

    // -----------------------------------------------------------------------
    // Name
    // -----------------------------------------------------------------------
    bool name_enabled = true;
    float name_size = 13.0f;
    Color name_color{1.0f, 1.0f, 1.0f, 1.0f};
    float name_opacity = 1.0f;
    bool name_shadow = true;
    bool name_outline = true;
    float name_outline_thickness = 1.0f;
    float name_shadow_opacity = 0.85f;

    // -----------------------------------------------------------------------
    // Weapon
    // -----------------------------------------------------------------------
    bool weapon_enabled = true;
    int weapon_mode = static_cast<int>(WeaponMode::Icon);
    float weapon_size = 12.0f;
    Color weapon_color{1.0f, 1.0f, 1.0f, 1.0f};
    float weapon_opacity = 1.0f;
    bool weapon_shadow = true;

    // -----------------------------------------------------------------------
    // Distance
    // -----------------------------------------------------------------------
    bool distance_enabled = true;
    int distance_format = static_cast<int>(DistanceFormat::Meters);
    float distance_size = 11.0f;
    Color distance_color{1.0f, 0.88f, 0.90f, 1.0f};
    float distance_opacity = 1.0f;
    bool distance_shadow = true;

    // -----------------------------------------------------------------------
    // Skeleton
    // -----------------------------------------------------------------------
    bool skeleton_enabled = true;
    float skeleton_thickness = 2.0f;
    Color skeleton_enemy_color{1.0f, 0.20f, 0.30f, 1.0f};
    Color skeleton_team_color{0.0f, 1.0f, 0.40f, 1.0f};
    float skeleton_opacity = 0.95f;
    bool skeleton_joints = true;
    float skeleton_joint_size = 2.5f;

    // -----------------------------------------------------------------------
    // UI state (persisted so expanded groups survive restart)
    // -----------------------------------------------------------------------
    std::array<bool, kGroupCount> panel_open{};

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

    // Optional host integration. When empty, the module reads its own process
    // (ReadProcessMemory on Windows, process_vm_readv on Linux).
    void set_reader(ReadMemoryFn reader);
    void set_font(ImFont* mono_font);
    void set_config_path(std::string path);
    const std::string& config_path() const;

    Config& config();
    const Config& config() const;

    // Loads JSON config if present and stores the client.dll base address.
    bool initialize(std::uintptr_t client_base, const std::string& config_path = std::string());
    void shutdown();

    bool load_config(const std::string& path);
    bool save_config(const std::string& path) const;
    bool save_config() const;

    // Reads game state and draws ESP through ImGui::GetBackgroundDrawList().
    // screen_w/screen_h <= 0 use ImGui display size; delta_time <= 0 uses the
    // internal clock.
    void render(float screen_w = 0.0f, float screen_h = 0.0f, float delta_time = -1.0f);

    // Compact X3D visual settings list. Call inside an ImGui window.
    void render_settings_ui();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace x3d::esp
