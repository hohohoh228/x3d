#pragma once

#include <imgui.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

// Standalone in-game menu rendered with ImGui DrawList calls. It is designed
// to be called from an internal Present hook:
//
//   x3d::ui::Menu menu;                       // once, after ImGui context exists
//   menu.initialize();                       // loads JSON config if present
//   menu.set_font(mono_font);                // JetBrains Mono / Consolas / Rajdhani
//   menu.set_panic_callback([&] { /* unload / exit cheat */ });
//
//   // inside Present hook, between ImGui::NewFrame() and ImGui::Render():
//   menu.render();
//
// Dependencies: ImGui and nlohmann/json only. Platform calls are limited to
// default config-path resolution (Windows LOCALAPPDATA / Linux XDG_CONFIG_HOME).

namespace x3d::ui {

struct Color {
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;

    constexpr Color() = default;
    constexpr Color(float red, float green, float blue, float alpha = 1.0f)
        : r(red), g(green), b(blue), a(alpha) {}
};

struct Config {
    // Theme / window appearance (saved in JSON).
    Color accent{1.0f, 0.102f, 0.235f, 1.0f};         // #FF1A3C
    Color accent_hover{1.0f, 0.302f, 0.427f, 1.0f};   // #FF4D6D
    Color accent_muted{0.541f, 0.063f, 0.125f, 1.0f}; // #8A1020
    Color window_bg{0.027f, 0.027f, 0.035f, 1.0f};    // #070709
    Color bg_top{0.043f, 0.043f, 0.055f, 1.0f};       // #0B0B0E
    Color bg_bottom{0.024f, 0.024f, 0.031f, 1.0f};    // #060608
    Color border{0.165f, 0.039f, 0.071f, 1.0f};       // #2A0A12
    Color card_bg{0.063f, 0.063f, 0.078f, 1.0f};      // #101014
    Color card_border{0.133f, 0.133f, 0.169f, 1.0f};  // #22222B
    Color text{0.910f, 0.910f, 0.933f, 1.0f};         // #E8E8EE
    Color text_secondary{0.478f, 0.478f, 0.533f, 1.0f}; // #7A7A88
    Color text_disabled{0.243f, 0.243f, 0.290f, 1.0f};  // #3E3E4A
    Color separator{0.102f, 0.102f, 0.133f, 1.0f};    // #1A1A22
    Color online{0.0f, 0.902f, 0.463f, 1.0f};         // #00E676

    float window_opacity = 0.90f;
    float glow_intensity = 0.80f;
    float corner_radius = 8.0f;
    float scanline_opacity = 0.07f;
    bool scanlines = true;
    bool vignette = true;
    bool noise = true;
    float animation_speed = 1.0f;

    // Window geometry (restored on start, updated on move/resize).
    float window_width = 840.0f;
    float window_height = 580.0f;
    float window_x = 110.0f;
    float window_y = 90.0f;
    int active_tab = 0;

    // Sample cheat / ESP settings driving the menu widgets.
    bool esp_enabled = true;
    bool boxes = true;
    bool names = true;
    bool health = true;
    bool team_check = true;
    bool skeleton = true;
    bool snaplines = false;
    bool visible_check = false;
    bool stream_proof = false;
    bool show_fps = true;
    float fov = 90.0f;
    float max_distance = 300.0f;
    float smoothing = 50.0f;
    int box_style = 0;
    Color box_color{1.0f, 0.102f, 0.235f, 1.0f};
    int weapon_mode = 0;
    ImGuiKey menu_key = ImGuiKey_Insert;
    ImGuiKey close_key = ImGuiKey_Escape;
    std::string profile_name = "guest";
    std::string version = "v0.6.7";
};

class Menu {
public:
    using PanicCallback = std::function<void()>;

    Menu();
    ~Menu();
    Menu(Menu&&) noexcept;
    Menu& operator=(Menu&&) noexcept;
    Menu(const Menu&) = delete;
    Menu& operator=(const Menu&) = delete;

    // Loads JSON config (if present). An empty path uses the platform default:
    //   Windows: %LOCALAPPDATA%\x3d\menu.json
    //   Linux:   $XDG_CONFIG_HOME/x3d/menu.json (or ~/.config/x3d/menu.json)
    bool initialize(const std::string& config_path = std::string());
    void shutdown();

    void set_config_path(std::string path);
    const std::string& config_path() const;
    void set_font(ImFont* font);
    void set_panic_callback(PanicCallback callback);

    Config& config();
    const Config& config() const;

    bool is_open() const;
    void set_open(bool open);
    bool panic_requested() const;
    void consume_panic();

    bool load_config(const std::string& path);
    bool save_config(const std::string& path) const;
    bool save_config() const;

    // Call once per frame inside the Present hook (after ImGui::NewFrame()).
    // Handles INSERT/ESC/bound keys, resize, drag, animations and drawing.
    void render();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace x3d::ui
