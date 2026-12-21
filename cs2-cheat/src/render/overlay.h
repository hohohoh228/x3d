#pragma once

#include <array>
#include <string>
#include <vector>

namespace render {

struct BonePoint {
    float x = 0.0f;
    float y = 0.0f;
};

// One player projected onto the screen. Coordinates are in overlay pixels.
struct EspBox {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    int health = 0;
    int team = 0;
    float distance_m = 0.0f;
    bool teammate = false;
    int armor = 0;
    bool visible = false;
    bool dormant = false;
    bool dead = false;
    std::string name;
    std::string weapon;
    std::array<BonePoint, 24> bones{};
    std::array<bool, 24> bone_valid{};
    // Osiris-style 8-corner OBB projected to screen (bit0=x, bit1=y, bit2=z).
    std::array<BonePoint, 8> corners{};
    bool corners_valid = false;
    bool has_view = false;
    float view_x1 = 0.0f;
    float view_y1 = 0.0f;
    float view_x2 = 0.0f;
    float view_y2 = 0.0f;
};

struct OffscreenArrow {
    float dir_x = 0.0f;
    float dir_y = 0.0f;
    float distance_m = 0.0f;
    bool teammate = false;
};

struct OverlayFrame {
    std::vector<EspBox> boxes;
    std::vector<OffscreenArrow> arrows;
    bool has_local = false;
    int local_health = 0;
    int local_team = 0;
    int entities = 0;
    int fps = 0;
    float game_fps = -1.0f; // real CS2 frame rate from global vars, <0 unknown
    float speed = -1.0f; // local player speed in game units/s, <0 unknown
    int ping = -1;       // local player latency in ms, <0 unknown
    int pid = 0;
    int screen_w = 0;
    int screen_h = 0;
    double uptime_s = 0.0;      // seconds since the cheat started
    std::string version;        // x3d version shown in HUD/menu
    std::string offsets_time;   // cs2-dumper snapshot timestamp
    bool offsets_cached = false;
    bool api_ok = false;        // cs2-dumper / update API reachable
    std::string status;         // short status line shown in the menu
};

// Platform overlay implementations:
//   src/render/overlay_win32.cpp -> layered ESP/watermark window + GDI menu window
//   src/render/overlay_linux.cpp -> X11/ARGB cairo overlay + in-window menu
// The overlay opens the menu automatically after injection; INSERT toggles it.
bool initialize_overlay();
void render_frame(const OverlayFrame& frame);
void screen_size(int& width, int& height);
void shutdown_overlay();

} // namespace render
