#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <mutex>
#include <string>
#include <vector>

#include "features/skins_catalog.h"

namespace cfg {

inline constexpr const char* kVersion = "v0.9.10";

// ---------------------------------------------------------------------------
// Runtime settings toggled from the in-game overlay menu. Atomic because the
// overlay UI, the cheat loop and the config saver run on different threads.
// ---------------------------------------------------------------------------
inline std::atomic<bool> esp_enabled{true};
inline std::atomic<bool> esp_boxes{true};
inline std::atomic<bool> esp_health{true};
inline std::atomic<bool> esp_distance{true};
inline std::atomic<bool> esp_snaplines{false};
inline std::atomic<bool> esp_teammates{false};
inline std::atomic<bool> esp_accents{true};
inline std::atomic<bool> esp_head_marker{false};
inline std::atomic<bool> esp_crosshair{false};
inline std::atomic<bool> esp_thick{false};
// ---- ESP customization ----
inline std::atomic<int> box_style_index{0};       // 0 full, 1 corner, 2 dashed, 3 gradient
inline std::atomic<int> box_thickness_px{2};
inline std::atomic<int> box_radius_px{3};
inline std::atomic<int> box_fill_pct{8};
inline std::atomic<int> box_color_index{0};
inline std::atomic<int> box_opacity_pct{100};
inline std::atomic<bool> glow_enabled{true};
inline std::atomic<int> glow_intensity_pct{70};
inline std::atomic<int> glow_layers_count{10};
inline std::atomic<int> glow_spread_px{4};
inline std::atomic<int> glow_pulse_pct{60};
inline std::atomic<bool> glow_gradient{true};
inline std::atomic<bool> box_outline{true};
inline std::atomic<bool> esp_scanlines{false};
inline std::atomic<int> health_position_index{0};  // 0 left,1 right,2 top,3 bottom
inline std::atomic<int> health_width_px{4};
inline std::atomic<bool> health_show_number{true};
inline std::atomic<int> health_color_mode_index{0}; // 0 dynamic,1 static
inline std::atomic<bool> health_gradient{true};
inline std::atomic<int> health_color_index{0};
inline std::atomic<int> health_opacity_pct{100};
inline std::atomic<int> armor_width_px{4};
inline std::atomic<bool> armor_show_number{false};
inline std::atomic<int> armor_opacity_pct{100};
inline std::atomic<int> name_color_index{0};
inline std::atomic<int> name_opacity_pct{100};
inline std::atomic<int> name_font_px{12};
inline std::atomic<int> weapon_color_index{0};
inline std::atomic<int> weapon_opacity_pct{100};
inline std::atomic<int> distance_format_index{0}; // 0 m,1 ft
inline std::atomic<int> distance_color_index{0};
inline std::atomic<int> distance_opacity_pct{100};
inline std::atomic<int> skeleton_thickness_px{2};
inline std::atomic<int> skeleton_color_index{0};
inline std::atomic<int> skeleton_opacity_pct{95};
inline std::atomic<bool> head_circle_enabled{true};
inline std::atomic<int> head_radius_px{7};
inline std::atomic<int> head_thickness_px{2};
inline std::atomic<int> head_color_index{0};
inline std::atomic<int> head_opacity_pct{100};
inline std::atomic<int> snapline_origin_index{0}; // 0 bottom,1 center
inline std::atomic<int> snapline_color_index{0};
inline std::atomic<int> snapline_opacity_pct{85};
inline std::atomic<int> arrows_size_px{12};
inline std::atomic<int> arrow_color_index{0};
inline std::atomic<int> arrows_opacity_pct{100};
inline std::atomic<bool> arrows_show_distance{true};
inline std::atomic<int> view_length{100};
inline std::atomic<int> view_color_index{0};
inline std::atomic<int> view_opacity_pct{85};
inline std::atomic<bool> team_check{false};
inline std::atomic<bool> dormant_check{true};
inline std::atomic<bool> dead_check{true};
inline std::atomic<int> max_distance_m{500};
inline std::atomic<bool> stream_proof{false};
inline std::atomic<int> fade_ms{200};
inline std::atomic<int> anim_speed_pct{100};
inline std::atomic<bool> skeleton_enabled{true};
inline std::atomic<bool> skeleton_joints{false};
inline std::atomic<bool> armor_enabled{true};
inline std::atomic<bool> names_enabled{true};
inline std::atomic<bool> weapons_enabled{true};
inline std::atomic<bool> arrows_enabled{true};
inline std::atomic<bool> visible_check{false};
inline std::atomic<bool> view_direction_enabled{false};
inline std::atomic<bool> fov_circle_enabled{false};
inline std::atomic<int> fov_radius{120};
// Aimbot (held-key gated, writes view angles only while aim_enabled + key held).
inline std::atomic<bool> aim_enabled{false};
inline std::atomic<int> aim_key_index{0};     // 0 ALT, 1 SHIFT, 2 CTRL
inline std::atomic<int> aim_smooth{4};        // 1 = snap, 20 = slow
inline std::atomic<int> aim_bone_index{0};    // 0 HEAD, 1 NECK, 2 CHEST
inline std::atomic<bool> aim_team_check{true};
inline std::atomic<bool> aim_visible_only{true};
inline std::atomic<bool> key_panel{false};
inline std::atomic<bool> speedometer{false};
inline std::atomic<bool> watermark{true};
inline std::atomic<bool> watermark_ping{true};
inline std::atomic<bool> watermark_speed{true};
inline std::atomic<bool> watermark_time{true};
inline std::atomic<bool> watermark_version{false};
inline std::atomic<bool> watermark_only_menu{true}; // hide watermark while menu closed
inline std::atomic<bool> show_active_features{true};
inline std::atomic<bool> show_fps{true};
inline std::atomic<bool> skin_changer{false};
// Skin changer selection (embedded catalog: 63 weapons, 2106 skins).
inline std::atomic<int> skin_weapon_index{0};
inline std::atomic<int> skin_index{0};
inline std::atomic<int> skin_wear_pct{0};        // 0..100 % (0 -> 0.001 factory new)
inline std::atomic<int> skin_pattern_seed{0};    // 0..1000
inline std::atomic<bool> skin_stattrak_enabled{false};
inline std::atomic<int> skin_stattrak_count{1};  // 0..9999
inline std::atomic<bool> menu_shadow{true};
// Panic button / hotkey: immediately stops the cheat and removes the overlay.
inline std::atomic<bool> panic{false};

// HUD / appearance settings.
inline std::atomic<int> menu_scale_index{1};       // 0=75%,1=100%,2=125%,3=150%,4=175%
inline std::atomic<int> watermark_pos{0};          // 0 TL, 1 TR, 2 BL, 3 BR
inline std::atomic<int> wm_opacity{90};            // 0..100, overall / watermark opacity
inline std::atomic<int> bg_opacity{95};            // 5..100, menu panel background opacity

// Customization settings.
inline std::atomic<int> accent_index{0};           // palette index, default #FF1A1A
inline std::atomic<int> glow_intensity{65};        // 0..100
inline std::atomic<bool> menu_scanlines{true};
inline std::atomic<int> scanline_intensity{30};    // 0..100
inline std::atomic<bool> vignette{true};
inline std::atomic<int> border_thickness{1};       // 1..4 px
inline std::atomic<int> corner_radius{6};          // 0..20 px
inline std::atomic<int> font_size{13};             // 10..22 px
inline std::atomic<int> anim_speed{100};           // 50..200 %
inline std::atomic<int> watermark_color_index{0};
inline std::atomic<bool> show_keybinds{true};
inline std::atomic<bool> terminal_cursor{true};
inline std::atomic<bool> section_collapse{true};
inline std::atomic<bool> blur_background{false};

// Saved menu geometry (device pixels, -1 = auto).
inline std::atomic<int> menu_w{-1};
inline std::atomic<int> menu_h{-1};
inline std::atomic<int> menu_pos_x{-1};
inline std::atomic<int> menu_pos_y{-1};

// Editable watermark text (mutex protected).
inline std::mutex wm_text_mutex;
inline std::string wm_text_storage{"x3d://cs2"};

inline std::string watermark_text() {
    std::lock_guard<std::mutex> lock(wm_text_mutex);
    return wm_text_storage;
}

inline void set_watermark_text(const std::string& text) {
    std::lock_guard<std::mutex> lock(wm_text_mutex);
    wm_text_storage = text.substr(0, 48);
}

// Small rolling event log shown in the menu footer ("offsets updated",
// "config saved", "preset applied", ...). Shared by the cheat loop and the UI.
inline std::mutex event_mutex;
inline std::string event_storage[3];
inline int event_count = 0;

inline void push_event(const std::string& text) {
    if (text.empty()) return;
    std::lock_guard<std::mutex> lock(event_mutex);
    for (int i = 2; i >= 1; --i) event_storage[i] = event_storage[i - 1];
    event_storage[0] = text.substr(0, 96);
    if (event_count < 3) ++event_count;
}

inline std::string last_event() {
    std::lock_guard<std::mutex> lock(event_mutex);
    return event_count > 0 ? event_storage[0] : std::string("ready");
}

inline std::string event_line() {
    std::lock_guard<std::mutex> lock(event_mutex);
    if (event_count <= 0) return "ready";
    std::string out;
    const int count = event_count < 3 ? event_count : 3;
    for (int i = 0; i < count; ++i) {
        if (!out.empty()) out += "  <-  ";
        out += event_storage[i];
    }
    return out;
}

// The overlay menu is split into left-hand tabs:
//   0 VISUAL, 1 MOVEMENT, 2 COMBAT, 3 RAGE, 4 HUD, 5 SKINS, 6 CUSTOM, 7 MISC
enum MenuTab : int {
    kTabEsp = 0,
    kTabVisual = 1,
    kTabMovement = 2,
    kTabCombat = 3,
    kTabRage = 4,
    kTabHud = 5,
    kTabSkins = 6,
    kTabCustom = 7,
    kTabMisc = 8,
    kTabCount = 9,
};

inline std::atomic<int> active_tab{0};
// Legacy per-tab collapse flags (kept for config compatibility).
inline std::atomic<bool> section_collapsed[kTabCount] = {
    false, false, false, false, false, false, false, false, false};

// Collapsible settings groups inside each tab (default: collapsed).
inline constexpr int kMaxMenuGroups = 32;
inline std::atomic<bool> group_open[kMaxMenuGroups] = {};

struct MenuTabInfo {
    const char* label;
    const char* tag;
};

inline const MenuTabInfo* menu_tabs() {
    static const MenuTabInfo tabs[kTabCount] = {
        {"ESP", "01"},
        {"VISUAL", "02"},
        {"MOVEMENT", "03"},
        {"COMBAT", "04"},
        {"RAGE", "05"},
        {"HUD", "06"},
        {"SKINS", "07"},
        {"CUSTOM", "08"},
        {"MISC", "09"},
    };
    return tabs;
}

// Strict red / black neon palette (accent picker and watermark picker).
struct PaletteColor {
    const char* hex;
    int r, g, b;
};

inline const PaletteColor* accent_palette() {
    static const PaletteColor colors[] = {
        {"#FF2E3B", 255, 46, 59},
        {"#FF3B30", 255, 59, 48},
        {"#FF5A36", 255, 90, 54},
        {"#FF2D55", 255, 45, 85},
        {"#E02424", 224, 36, 36},
    };
    return colors;
}

inline const PaletteColor* watermark_palette() {
    static const PaletteColor colors[] = {
        {"#FF2E3B", 255, 46, 59},
        {"#FF4D4D", 255, 77, 77},
        {"#FF6A3D", 255, 106, 61},
        {"#FF9A9A", 255, 154, 154},
        {"#FFD9DB", 255, 217, 219},
    };
    return colors;
}

inline int palette_count() { return 5; }

inline PaletteColor accent_color() {
    int index = accent_index.load();
    if (index < 0 || index >= palette_count()) index = 0;
    return accent_palette()[index];
}

inline PaletteColor watermark_color() {
    int index = watermark_color_index.load();
    if (index < 0 || index >= palette_count()) index = 0;
    return watermark_palette()[index];
}

inline const char* const* menu_scale_options() {
    static const char* const options[] = {"75%", "100%", "125%", "150%", "175%"};
    return options;
}

inline const char* const* watermark_pos_options() {
    static const char* const options[] = {"TOP LEFT", "TOP RIGHT", "BOTTOM LEFT",
                                         "BOTTOM RIGHT"};
    return options;
}

inline const char* const* accent_options() {
    static const char* const options[] = {"#FF1A1A", "#FF3B30", "#FF5A36", "#FF2D55",
                                         "#E02424"};
    return options;
}

inline const char* const* watermark_color_options() {
    static const char* const options[] = {"#FF1A1A", "#FF4D4D", "#FF6A3D", "#FF9A9A",
                                         "#FFDADA"};
    return options;
}

enum class ItemKind { Toggle, Choice, Slider, Range, Text, Action, Header };

struct MenuItem {
    int tab;
    const char* label;
    ItemKind kind;
    std::atomic<bool>* value;   // Toggle
    std::atomic<int>* choice;   // Choice / Slider / Range
    const char* const* options; // Choice / Slider labels
    int option_count;
    int min_value;              // Range
    int max_value;              // Range
    int step;                   // Range
    const char* unit;           // Range suffix
    // Group metadata (used by collapsible group headers inside tabs).
    std::atomic<bool>* group_toggle = nullptr;
    int group_index = -1;
    bool is_group_header = false;
};

inline MenuItem toggle_item(int tab, const char* label, std::atomic<bool>* value) {
    return MenuItem{tab, label, ItemKind::Toggle, value, nullptr, nullptr, 0, 0, 0, 1, ""};
}

inline MenuItem choice_item(int tab, const char* label, std::atomic<int>* choice,
                            const char* const* options, int option_count) {
    return MenuItem{tab, label, ItemKind::Choice, nullptr, choice, options, option_count,
                    0, 0, 1, ""};
}

inline MenuItem slider_item(int tab, const char* label, std::atomic<int>* value,
                            const char* const* options, int option_count) {
    return MenuItem{tab, label, ItemKind::Slider, nullptr, value, options, option_count,
                    0, 0, 1, ""};
}

inline MenuItem range_item(int tab, const char* label, std::atomic<int>* value, int min_value,
                           int max_value, int step, const char* unit) {
    return MenuItem{tab, label, ItemKind::Range, nullptr, value, nullptr, 0, min_value,
                    max_value, step, unit};
}

inline MenuItem text_item(int tab, const char* label) {
    return MenuItem{tab, label, ItemKind::Text, nullptr, nullptr, nullptr, 0, 0, 0, 1, ""};
}

inline MenuItem action_item(int tab, const char* label) {
    return MenuItem{tab, label, ItemKind::Action, nullptr, nullptr, nullptr, 0, 0, 0, 1, ""};
}

inline MenuItem header_item(int tab, const char* label) {
    return MenuItem{tab, label, ItemKind::Header, nullptr, nullptr, nullptr, 0, 0, 0, 1, ""};
}

// Single source of truth for the menu rows on Windows and Linux so both
// overlays look and behave the same.
inline const char* const* box_style_options() { static const char* const o[] = {"FULL", "CORNER", "DASHED", "GRADIENT", "3D", "3D CORNERS"}; return o; }
inline const char* const* bar_pos_options() { static const char* const o[] = {"LEFT", "RIGHT", "TOP", "BOTTOM"}; return o; }
inline const char* const* onoff_color_options() { static const char* const o[] = {"DYNAMIC", "STATIC"}; return o; }
inline const char* const* distance_unit_options() { static const char* const o[] = {"METERS", "FEET"}; return o; }
inline const char* const* snapline_origin_options() { static const char* const o[] = {"BOTTOM", "CENTER"}; return o; }
inline const char* const* esp_color_options() { static const char* const o[] = {"RED", "PINK", "ORANGE", "WHITE", "CYAN", "YELLOW"}; return o; }
inline const char* const* rgb_color_options() { static const char* const o[] = {"RED", "PINK", "ORANGE", "WHITE", "CYAN", "YELLOW"}; return o; }
inline const char* const* aim_key_options() { static const char* const o[] = {"ALT", "SHIFT", "CTRL"}; return o; }
inline const char* const* aim_bone_options() { static const char* const o[] = {"HEAD", "NECK", "CHEST"}; return o; }

inline std::vector<MenuItem> menu_items() {
    std::vector<MenuItem> items;
    int gid = 0;
    auto add_group = [&](int tab, const char* title, std::atomic<bool>* toggle,
                         std::initializer_list<MenuItem> group_items) {
        MenuItem header = header_item(tab, title);
        header.is_group_header = true;
        header.group_toggle = toggle;
        header.group_index = gid;
        items.push_back(header);
        for (MenuItem item : group_items) {
            item.group_index = gid;
            items.push_back(item);
        }
        ++gid;
    };

    // -----------------------------------------------------------------------
    // ESP tab: compact collapsible groups instead of one long flat sheet.
    // -----------------------------------------------------------------------
    add_group(kTabEsp, "// ESP BOX", &esp_boxes, {
        toggle_item(kTabEsp, "ESP", &esp_enabled),
        toggle_item(kTabEsp, "BOXES", &esp_boxes),
        choice_item(kTabEsp, "BOX STYLE", &box_style_index, box_style_options(), 6),
        range_item(kTabEsp, "BOX THICKNESS", &box_thickness_px, 1, 5, 1, " px"),
        range_item(kTabEsp, "BOX RADIUS", &box_radius_px, 0, 12, 1, " px"),
        range_item(kTabEsp, "BOX FILL", &box_fill_pct, 0, 50, 2, "%"),
        choice_item(kTabEsp, "BOX COLOR", &box_color_index, esp_color_options(), 6),
        range_item(kTabEsp, "BOX OPACITY", &box_opacity_pct, 10, 100, 10, "%"),
        toggle_item(kTabEsp, "OUTLINE", &box_outline),
        toggle_item(kTabEsp, "CORNER ACCENTS", &esp_accents),
        toggle_item(kTabEsp, "HEAD MARKER", &esp_head_marker),
        toggle_item(kTabEsp, "THICK FRAMES", &esp_thick),
    });
    add_group(kTabEsp, "// GLOW", &glow_enabled, {
        toggle_item(kTabEsp, "GLOW", &glow_enabled),
        range_item(kTabEsp, "GLOW INTENSITY", &glow_intensity_pct, 0, 100, 10, "%"),
        range_item(kTabEsp, "GLOW LAYERS", &glow_layers_count, 4, 16, 2, ""),
        range_item(kTabEsp, "GLOW SPREAD", &glow_spread_px, 0, 12, 1, " px"),
        range_item(kTabEsp, "GLOW PULSE", &glow_pulse_pct, 0, 100, 10, "%"),
        toggle_item(kTabEsp, "GLOW GRADIENT", &glow_gradient),
        toggle_item(kTabEsp, "SCANLINES", &esp_scanlines),
    });
    add_group(kTabEsp, "// HEALTH", &esp_health, {
        toggle_item(kTabEsp, "HEALTH BAR", &esp_health),
        choice_item(kTabEsp, "HEALTH POSITION", &health_position_index, bar_pos_options(), 4),
        range_item(kTabEsp, "HEALTH WIDTH", &health_width_px, 2, 12, 1, " px"),
        toggle_item(kTabEsp, "HEALTH NUMBER", &health_show_number),
        choice_item(kTabEsp, "HEALTH COLOR", &health_color_mode_index, onoff_color_options(), 2),
        toggle_item(kTabEsp, "HEALTH GRADIENT", &health_gradient),
        choice_item(kTabEsp, "STATIC HP COLOR", &health_color_index, esp_color_options(), 6),
        range_item(kTabEsp, "HEALTH OPACITY", &health_opacity_pct, 10, 100, 10, "%"),
    });
    add_group(kTabEsp, "// ARMOR", &armor_enabled, {
        toggle_item(kTabEsp, "ARMOR BAR", &armor_enabled),
        range_item(kTabEsp, "ARMOR WIDTH", &armor_width_px, 2, 12, 1, " px"),
        toggle_item(kTabEsp, "ARMOR NUMBER", &armor_show_number),
        range_item(kTabEsp, "ARMOR OPACITY", &armor_opacity_pct, 10, 100, 10, "%"),
    });
    add_group(kTabEsp, "// NAME", &names_enabled, {
        toggle_item(kTabEsp, "NAMES", &names_enabled),
        range_item(kTabEsp, "NAME SIZE", &name_font_px, 9, 22, 1, " px"),
        choice_item(kTabEsp, "NAME COLOR", &name_color_index, esp_color_options(), 6),
        range_item(kTabEsp, "NAME OPACITY", &name_opacity_pct, 10, 100, 10, "%"),
    });
    add_group(kTabEsp, "// WEAPON", &weapons_enabled, {
        toggle_item(kTabEsp, "WEAPONS", &weapons_enabled),
        choice_item(kTabEsp, "WEAPON COLOR", &weapon_color_index, esp_color_options(), 6),
        range_item(kTabEsp, "WEAPON OPACITY", &weapon_opacity_pct, 10, 100, 10, "%"),
    });
    add_group(kTabEsp, "// DISTANCE", &esp_distance, {
        toggle_item(kTabEsp, "DISTANCE", &esp_distance),
        choice_item(kTabEsp, "DISTANCE UNIT", &distance_format_index, distance_unit_options(), 2),
        choice_item(kTabEsp, "DISTANCE COLOR", &distance_color_index, esp_color_options(), 6),
        range_item(kTabEsp, "DISTANCE OPACITY", &distance_opacity_pct, 10, 100, 10, "%"),
    });
    add_group(kTabEsp, "// SKELETON", &skeleton_enabled, {
        toggle_item(kTabEsp, "SKELETON", &skeleton_enabled),
        toggle_item(kTabEsp, "SKELETON JOINTS", &skeleton_joints),
        range_item(kTabEsp, "SKELETON WIDTH", &skeleton_thickness_px, 1, 5, 1, " px"),
        choice_item(kTabEsp, "SKELETON COLOR", &skeleton_color_index, esp_color_options(), 6),
        range_item(kTabEsp, "SKELETON OPACITY", &skeleton_opacity_pct, 10, 100, 10, "%"),
    });
    add_group(kTabEsp, "// HEAD CIRCLE", &head_circle_enabled, {
        toggle_item(kTabEsp, "HEAD CIRCLE", &head_circle_enabled),
        range_item(kTabEsp, "HEAD RADIUS", &head_radius_px, 4, 20, 1, " px"),
        range_item(kTabEsp, "HEAD THICKNESS", &head_thickness_px, 1, 5, 1, " px"),
        choice_item(kTabEsp, "HEAD COLOR", &head_color_index, esp_color_options(), 6),
        range_item(kTabEsp, "HEAD OPACITY", &head_opacity_pct, 10, 100, 10, "%"),
    });
    add_group(kTabEsp, "// SNAPLINES", &esp_snaplines, {
        toggle_item(kTabEsp, "SNAPLINES", &esp_snaplines),
        choice_item(kTabEsp, "SNAPLINE FROM", &snapline_origin_index, snapline_origin_options(), 2),
        choice_item(kTabEsp, "SNAPLINE COLOR", &snapline_color_index, esp_color_options(), 6),
        range_item(kTabEsp, "SNAPLINE OPACITY", &snapline_opacity_pct, 10, 100, 10, "%"),
    });
    add_group(kTabEsp, "// ARROWS & VIEW", &arrows_enabled, {
        toggle_item(kTabEsp, "OFF-SCREEN ARROWS", &arrows_enabled),
        toggle_item(kTabEsp, "ARROW DISTANCE", &arrows_show_distance),
        range_item(kTabEsp, "ARROW SIZE", &arrows_size_px, 6, 30, 2, " px"),
        choice_item(kTabEsp, "ARROW COLOR", &arrow_color_index, esp_color_options(), 6),
        range_item(kTabEsp, "ARROW OPACITY", &arrows_opacity_pct, 10, 100, 10, "%"),
        toggle_item(kTabEsp, "VIEW DIRECTION", &view_direction_enabled),
        range_item(kTabEsp, "VIEW LENGTH", &view_length, 30, 250, 10, " u"),
        choice_item(kTabEsp, "VIEW COLOR", &view_color_index, esp_color_options(), 6),
        range_item(kTabEsp, "VIEW OPACITY", &view_opacity_pct, 10, 100, 10, "%"),
    });
    add_group(kTabEsp, "// FILTERS", &team_check, {
        toggle_item(kTabEsp, "TEAM CHECK", &team_check),
        toggle_item(kTabEsp, "VISIBLE CHECK", &visible_check),
        toggle_item(kTabEsp, "DORMANT CHECK", &dormant_check),
        toggle_item(kTabEsp, "DEAD CHECK", &dead_check),
        range_item(kTabEsp, "MAX DISTANCE", &max_distance_m, 50, 1000, 50, " m"),
        toggle_item(kTabEsp, "STREAM PROOF", &stream_proof),
        range_item(kTabEsp, "FADE SPEED", &fade_ms, 50, 1000, 50, " ms"),
        range_item(kTabEsp, "ANIM SPEED", &anim_speed_pct, 50, 200, 25, "%"),
        toggle_item(kTabEsp, "WATERMARK", &watermark),
        toggle_item(kTabEsp, "FPS COUNTER", &show_fps),
    });

    // -----------------------------------------------------------------------
    // VISUAL
    // -----------------------------------------------------------------------
    add_group(kTabVisual, "// VISUAL // PLAYERS", &esp_enabled, {
        toggle_item(kTabVisual, "ESP", &esp_enabled),
        toggle_item(kTabVisual, "BOXES", &esp_boxes),
        toggle_item(kTabVisual, "TEAMMATES", &esp_teammates),
        toggle_item(kTabVisual, "VISIBLE CHECK", &visible_check),
    });
    add_group(kTabVisual, "// VISUAL // SKELETON", &skeleton_enabled, {
        toggle_item(kTabVisual, "SKELETON", &skeleton_enabled),
        toggle_item(kTabVisual, "SKELETON JOINTS", &skeleton_joints),
        toggle_item(kTabVisual, "ARMOR BARS", &armor_enabled),
    });
    add_group(kTabVisual, "// VISUAL // MARKERS", &names_enabled, {
        toggle_item(kTabVisual, "CORNER ACCENTS", &esp_accents),
        toggle_item(kTabVisual, "HEAD MARKER", &esp_head_marker),
        toggle_item(kTabVisual, "NAMES", &names_enabled),
        toggle_item(kTabVisual, "WEAPONS", &weapons_enabled),
    });
    add_group(kTabVisual, "// VISUAL // EXTRAS", &arrows_enabled, {
        toggle_item(kTabVisual, "OFF-SCREEN ARROWS", &arrows_enabled),
        toggle_item(kTabVisual, "VIEW DIRECTION", &view_direction_enabled),
    });

    // -----------------------------------------------------------------------
    // MOVEMENT
    // -----------------------------------------------------------------------
    add_group(kTabMovement, "// MOVEMENT // INPUT", &key_panel, {
        toggle_item(kTabMovement, "KEY PANEL", &key_panel),
        toggle_item(kTabMovement, "SPEEDOMETER", &speedometer),
    });

    // -----------------------------------------------------------------------
    // COMBAT
    // -----------------------------------------------------------------------
    add_group(kTabCombat, "// COMBAT // HEALTH", &esp_health, {
        toggle_item(kTabCombat, "HEALTH BARS", &esp_health),
    });
    add_group(kTabCombat, "// COMBAT // DISTANCE", &esp_distance, {
        toggle_item(kTabCombat, "DISTANCE", &esp_distance),
    });
    add_group(kTabCombat, "// COMBAT // CROSSHAIR", &esp_crosshair, {
        toggle_item(kTabCombat, "CROSSHAIR", &esp_crosshair),
    });
    add_group(kTabCombat, "// COMBAT // AIMBOT", &aim_enabled, {
        toggle_item(kTabCombat, "AIMBOT", &aim_enabled),
        choice_item(kTabCombat, "AIM KEY", &aim_key_index, aim_key_options(), 3),
        range_item(kTabCombat, "AIM FOV", &fov_radius, 40, 400, 10, " px"),
        range_item(kTabCombat, "AIM SMOOTH", &aim_smooth, 1, 20, 1, ""),
        choice_item(kTabCombat, "AIM BONE", &aim_bone_index, aim_bone_options(), 3),
        toggle_item(kTabCombat, "AIM TEAM CHECK", &aim_team_check),
        toggle_item(kTabCombat, "AIM VISIBLE ONLY", &aim_visible_only),
        toggle_item(kTabCombat, "SHOW FOV CIRCLE", &fov_circle_enabled),
    });

    // -----------------------------------------------------------------------
    // RAGE
    // -----------------------------------------------------------------------
    add_group(kTabRage, "// RAGE // SNAPLINES", &esp_snaplines, {
        toggle_item(kTabRage, "SNAPLINES", &esp_snaplines),
    });
    add_group(kTabRage, "// RAGE // THICK FRAMES", &esp_thick, {
        toggle_item(kTabRage, "THICK FRAMES", &esp_thick),
    });

    // -----------------------------------------------------------------------
    // HUD
    // -----------------------------------------------------------------------
    add_group(kTabHud, "// HUD // OVERLAY", &watermark, {
        slider_item(kTabHud, "MENU SCALE", &menu_scale_index, menu_scale_options(), 5),
        toggle_item(kTabHud, "WATERMARK", &watermark),
        choice_item(kTabHud, "WM POSITION", &watermark_pos, watermark_pos_options(), 4),
        range_item(kTabHud, "WM OPACITY", &wm_opacity, 0, 100, 10, "%"),
        toggle_item(kTabHud, "WM PING", &watermark_ping),
        toggle_item(kTabHud, "WM SPEED", &watermark_speed),
        toggle_item(kTabHud, "WM TIME", &watermark_time),
        toggle_item(kTabHud, "WM VERSION", &watermark_version),
        toggle_item(kTabHud, "WM ONLY IN MENU", &watermark_only_menu),
        toggle_item(kTabHud, "FPS COUNTER", &show_fps),
        toggle_item(kTabHud, "ACTIVE FEATURES", &show_active_features),
        toggle_item(kTabHud, "KEYBIND HUD", &show_keybinds),
        range_item(kTabHud, "BG OPACITY", &bg_opacity, 5, 100, 5, "%"),
    });

    // -----------------------------------------------------------------------
    // SKINS
    // -----------------------------------------------------------------------
    add_group(kTabSkins, "// SKINS // CHANGER", &skin_changer, {
        toggle_item(kTabSkins, "SKIN CHANGER", &skin_changer),
        choice_item(kTabSkins, "SKIN WEAPON", &skin_weapon_index, skins::weapon_names(),
                    skins::kSkinWeaponCount),
        choice_item(kTabSkins, "SKIN", &skin_index,
                    skins::skin_weapon(skin_weapon_index.load()).skin_names,
                    skins::skin_weapon(skin_weapon_index.load()).skin_count),
        range_item(kTabSkins, "SKIN WEAR", &skin_wear_pct, 0, 100, 1, "%"),
        range_item(kTabSkins, "SKIN SEED", &skin_pattern_seed, 0, 1000, 1, ""),
        toggle_item(kTabSkins, "STATTRACK", &skin_stattrak_enabled),
        range_item(kTabSkins, "STATTRACK COUNT", &skin_stattrak_count, 0, 9999, 10, ""),
    });

    // -----------------------------------------------------------------------
    // CUSTOM
    // -----------------------------------------------------------------------
    add_group(kTabCustom, "// CUSTOM // THEME", &vignette, {
        choice_item(kTabCustom, "ACCENT COLOR", &accent_index, accent_options(), 5),
        range_item(kTabCustom, "GLOW INTENSITY", &glow_intensity, 0, 100, 5, "%"),
        toggle_item(kTabCustom, "VIGNETTE", &vignette),
        range_item(kTabCustom, "BORDER THICKNESS", &border_thickness, 1, 4, 1, " px"),
        range_item(kTabCustom, "CORNER RADIUS", &corner_radius, 0, 20, 2, " px"),
        range_item(kTabCustom, "FONT SIZE", &font_size, 10, 22, 1, " px"),
        range_item(kTabCustom, "ANIMATION SPEED", &anim_speed, 50, 200, 25, "%"),
        toggle_item(kTabCustom, "BLUR BACKGROUND", &blur_background),
    });
    add_group(kTabCustom, "// CUSTOM // CRT & TEXT", &menu_scanlines, {
        toggle_item(kTabCustom, "SCANLINES", &menu_scanlines),
        range_item(kTabCustom, "SCANLINE LEVEL", &scanline_intensity, 0, 100, 10, "%"),
        toggle_item(kTabCustom, "TERMINAL CURSOR", &terminal_cursor),
        text_item(kTabCustom, "WATERMARK TEXT"),
        choice_item(kTabCustom, "WATERMARK COLOR", &watermark_color_index,
                    watermark_color_options(), 5),
    });
    add_group(kTabCustom, "// CUSTOM // INTERFACE", &show_keybinds, {
        toggle_item(kTabCustom, "SHOW KEYBINDS", &show_keybinds),
        toggle_item(kTabCustom, "SECTION COLLAPSE", &section_collapse),
    });

    // -----------------------------------------------------------------------
    // MISC
    // -----------------------------------------------------------------------
    add_group(kTabMisc, "// MISC // PRESETS & OVERLAY", &menu_shadow, {
        action_item(kTabMisc, "PRESET // LEGIT"),
        action_item(kTabMisc, "PRESET // RAGE"),
        action_item(kTabMisc, "PRESET // HVH"),
        action_item(kTabMisc, "RESET // DEFAULTS"),
        toggle_item(kTabMisc, "PANEL SHADOW", &menu_shadow),
        action_item(kTabMisc, "PANIC // UNLOAD"),
    });

    return items;
}

struct TabGroupRef {
    int header_index = -1;
    std::vector<int> items;
};

// Groups of the selected tab, referencing indices in menu_items().
inline std::vector<TabGroupRef> tab_groups(int tab) {
    std::vector<TabGroupRef> groups;
    const std::vector<MenuItem> items = menu_items();
    TabGroupRef* current = nullptr;
    for (std::size_t i = 0; i < items.size(); ++i) {
        const MenuItem& item = items[i];
        if (item.tab != tab) continue;
        if (item.kind == ItemKind::Header && item.is_group_header) {
            groups.push_back(TabGroupRef{static_cast<int>(i), {}});
            current = &groups.back();
        } else if (current != nullptr) {
            current->items.push_back(static_cast<int>(i));
        }
    }
    return groups;
}

inline int menu_group_count() {
    int count = 0;
    for (const MenuItem& item : menu_items()) {
        if (item.kind == ItemKind::Header && item.is_group_header) ++count;
    }
    return count;
}

inline bool show_watermark_now(bool menu_open) {
    return watermark.load() && (!watermark_only_menu.load() || menu_open);
}
// ---------------------------------------------------------------------------
// New card-based "Cheat Console" UI (v0.9.0)
// 6 tabs, 2-column module cards, inline options, search, profiles.
// ---------------------------------------------------------------------------
inline constexpr int kUiTabCount = 6;
inline constexpr int kMaxUiCards = 32;
inline std::atomic<bool> ui_card_open[kMaxUiCards] = {};

// Accordion: at most one expanded feature at a time.
inline void toggle_ui_card(int card_index) {
    if (card_index < 0 || card_index >= kMaxUiCards) return;
    const bool opening = !ui_card_open[card_index].load();
    if (opening) {
        for (int i = 0; i < kMaxUiCards; ++i) {
            if (i != card_index) ui_card_open[i].store(false);
        }
    }
    ui_card_open[card_index].store(opening);
}

inline const MenuTabInfo* ui_tabs() {
    static const MenuTabInfo tabs[kUiTabCount] = {
        {"VISION", "01"},
        {"MOVEMENT", "02"},
        {"COMBAT", "03"},
        {"HUD", "04"},
        {"LOADOUT", "05"},
        {"CUSTOM", "06"},
    };
    return tabs;
}

struct UiCard {
    int tab = 0;
    const char* id = "";
    const char* title = "";
    const char* desc = "";
    std::atomic<bool>* toggle = nullptr;
    int cost = 1;
    const char* overhead = "0.1ms";
    const char* locked_reason = nullptr;
    std::vector<MenuItem> options;
};

inline std::vector<UiCard> ui_cards() {
    std::vector<UiCard> out;
    auto add = [&out](int tab, const char* id, const char* title, const char* desc,
                      std::atomic<bool>* toggle, int cost, const char* overhead,
                      const char* locked_reason, std::initializer_list<MenuItem> options) {
        UiCard c;
        c.tab = tab;
        c.id = id;
        c.title = title;
        c.desc = desc;
        c.toggle = toggle;
        c.cost = cost;
        c.overhead = overhead;
        c.locked_reason = locked_reason;
        c.options.assign(options.begin(), options.end());
        out.push_back(std::move(c));
    };

    // [01] VISION
    add(0, "skeleton_reveal", "SKELETON", "Render enemy bone rigs through walls in real time.",
        &skeleton_enabled, 1, "0.3ms", nullptr, {
            toggle_item(0, "SKELETON JOINTS", &skeleton_joints),
            range_item(0, "SKELETON WIDTH", &skeleton_thickness_px, 1, 5, 1, " px"),
            choice_item(0, "SKELETON COLOR", &skeleton_color_index, esp_color_options(), 6),
            range_item(0, "SKELETON OPACITY", &skeleton_opacity_pct, 10, 100, 10, "%"),
        });
    add(0, "names", "NAMES", "Show player names centred above each box.",
        &names_enabled, 1, "0.1ms", nullptr, {
            range_item(0, "NAME SIZE", &name_font_px, 9, 22, 1, " px"),
            choice_item(0, "NAME COLOR", &name_color_index, esp_color_options(), 6),
            range_item(0, "NAME OPACITY", &name_opacity_pct, 10, 100, 10, "%"),
        });
    add(0, "distance", "DISTANCE", "Show distance to each player below the box.",
        &esp_distance, 1, "0.1ms", nullptr, {
            choice_item(0, "DISTANCE UNIT", &distance_format_index, distance_unit_options(), 2),
            choice_item(0, "DISTANCE COLOR", &distance_color_index, esp_color_options(), 6),
            range_item(0, "DISTANCE OPACITY", &distance_opacity_pct, 10, 100, 10, "%"),
        });
    add(0, "head_circle", "HEAD_CIRCLE", "Mark the enemy head with a neon circle.",
        &head_circle_enabled, 1, "0.1ms", nullptr, {
            range_item(0, "HEAD RADIUS", &head_radius_px, 4, 20, 1, " px"),
            range_item(0, "HEAD THICKNESS", &head_thickness_px, 1, 5, 1, " px"),
            choice_item(0, "HEAD COLOR", &head_color_index, esp_color_options(), 6),
            range_item(0, "HEAD OPACITY", &head_opacity_pct, 10, 100, 10, "%"),
        });
    add(0, "health_bar", "HEALTH_BAR", "Draw a horizontal health bar under each enemy box.",
        &esp_health, 1, "0.1ms", nullptr, {
            choice_item(0, "HEALTH POSITION", &health_position_index, bar_pos_options(), 4),
            range_item(0, "HEALTH WIDTH", &health_width_px, 2, 12, 1, " px"),
            toggle_item(0, "HEALTH NUMBER", &health_show_number),
            choice_item(0, "HEALTH COLOR", &health_color_mode_index, onoff_color_options(), 2),
            toggle_item(0, "HEALTH GRADIENT", &health_gradient),
            choice_item(0, "STATIC HP COLOR", &health_color_index, esp_color_options(), 6),
            range_item(0, "HEALTH OPACITY", &health_opacity_pct, 10, 100, 10, "%"),
        });
    add(0, "weapons", "WEAPONS", "Print the active weapon name under each player.",
        &weapons_enabled, 1, "0.1ms", nullptr, {
            choice_item(0, "WEAPON COLOR", &weapon_color_index, esp_color_options(), 6),
            range_item(0, "WEAPON OPACITY", &weapon_opacity_pct, 10, 100, 10, "%"),
        });
    add(0, "armor_bar", "ARMOR_BAR", "Draw an armor bar beside the health bar.",
        &armor_enabled, 1, "0.1ms", nullptr, {
            range_item(0, "ARMOR WIDTH", &armor_width_px, 2, 12, 1, " px"),
            toggle_item(0, "ARMOR NUMBER", &armor_show_number),
            range_item(0, "ARMOR OPACITY", &armor_opacity_pct, 10, 100, 10, "%"),
        });
    add(0, "glow_trace", "GLOW", "Tint enemy silhouettes with a soft neon rim glow.",
        &glow_enabled, 1, "0.2ms", nullptr, {
            toggle_item(0, "GLOW", &glow_enabled),
            range_item(0, "GLOW INTENSITY", &glow_intensity_pct, 0, 100, 10, "%"),
            range_item(0, "GLOW LAYERS", &glow_layers_count, 4, 16, 2, ""),
            range_item(0, "GLOW SPREAD", &glow_spread_px, 0, 12, 1, " px"),
            range_item(0, "GLOW PULSE", &glow_pulse_pct, 0, 100, 10, "%"),
            toggle_item(0, "GLOW GRADIENT", &glow_gradient),
            toggle_item(0, "SCANLINES", &esp_scanlines),
        });
    add(0, "box_esp", "BOX_ESP", "Draw a tight hitbox box around enemy players.",
        &esp_boxes, 2, "0.4ms", nullptr, {
            toggle_item(0, "ESP MASTER", &esp_enabled),
            toggle_item(0, "BOXES", &esp_boxes),
            choice_item(0, "BOX STYLE", &box_style_index, box_style_options(), 6),
            range_item(0, "BOX THICKNESS", &box_thickness_px, 1, 5, 1, " px"),
            range_item(0, "BOX RADIUS", &box_radius_px, 0, 12, 1, " px"),
            range_item(0, "BOX FILL", &box_fill_pct, 0, 50, 2, "%"),
            choice_item(0, "BOX COLOR", &box_color_index, esp_color_options(), 6),
            range_item(0, "BOX OPACITY", &box_opacity_pct, 10, 100, 10, "%"),
            toggle_item(0, "OUTLINE", &box_outline),
            toggle_item(0, "CORNER ACCENTS", &esp_accents),
            toggle_item(0, "HEAD MARKER", &esp_head_marker),
            toggle_item(0, "THICK FRAMES", &esp_thick),
        });
    add(0, "snaplines", "SNAPLINES", "Draw lines from the screen edge to enemy boxes.",
        &esp_snaplines, 1, "0.1ms", nullptr, {
            choice_item(0, "SNAPLINE FROM", &snapline_origin_index, snapline_origin_options(), 2),
            choice_item(0, "SNAPLINE COLOR", &snapline_color_index, esp_color_options(), 6),
            range_item(0, "SNAPLINE OPACITY", &snapline_opacity_pct, 10, 100, 10, "%"),
        });
    add(0, "arrows", "ARROWS", "Point toward enemies outside your field of view.",
        &arrows_enabled, 1, "0.2ms", nullptr, {
            toggle_item(0, "ARROW DISTANCE", &arrows_show_distance),
            range_item(0, "ARROW SIZE", &arrows_size_px, 6, 30, 2, " px"),
            choice_item(0, "ARROW COLOR", &arrow_color_index, esp_color_options(), 6),
            range_item(0, "ARROW OPACITY", &arrows_opacity_pct, 10, 100, 10, "%"),
        });
    add(0, "view_direction", "VIEW_DIRECTION", "Show the direction each player is aiming.",
        &view_direction_enabled, 1, "0.1ms", nullptr, {
            range_item(0, "VIEW LENGTH", &view_length, 30, 250, 10, " u"),
            choice_item(0, "VIEW COLOR", &view_color_index, esp_color_options(), 6),
            range_item(0, "VIEW OPACITY", &view_opacity_pct, 10, 100, 10, "%"),
        });
    add(0, "filters", "FILTERS", "Control which players are rendered by ESP.",
        &team_check, 2, "0.2ms", nullptr, {
            toggle_item(0, "TEAM CHECK", &team_check),
            toggle_item(0, "VISIBLE CHECK", &visible_check),
            toggle_item(0, "DORMANT CHECK", &dormant_check),
            toggle_item(0, "DEAD CHECK", &dead_check),
            toggle_item(0, "TEAMMATES", &esp_teammates),
            range_item(0, "MAX DISTANCE", &max_distance_m, 50, 1000, 50, " m"),
            toggle_item(0, "STREAM PROOF", &stream_proof),
            range_item(0, "FADE SPEED", &fade_ms, 50, 1000, 50, " ms"),
            range_item(0, "ANIM SPEED", &anim_speed_pct, 50, 200, 25, "%"),
        });

    // [02] MOVEMENT
    add(1, "key_panel", "KEY_PANEL", "Show WASD / SPACE / SHIFT / CTRL input on screen.",
        &key_panel, 1, "0.1ms", nullptr, {});
    add(1, "speedometer", "SPEEDOMETER", "Show local player movement speed in units per second.",
        &speedometer, 1, "0.1ms", nullptr, {});

    // [03] COMBAT
    add(2, "crosshair", "CROSSHAIR", "Draw a compact neon crosshair in the screen centre.",
        &esp_crosshair, 1, "0.1ms", nullptr, {});
    add(2, "aimbot", "AIMBOT", "Hold the aim key to steer your view to the closest enemy in FOV.",
        &aim_enabled, 2, "0.6ms", nullptr, {
            toggle_item(0, "AIMBOT", &aim_enabled),
            choice_item(0, "HOLD KEY", &aim_key_index, aim_key_options(), 3),
            range_item(0, "AIM FOV", &fov_radius, 40, 400, 10, " px"),
            range_item(0, "SMOOTHING", &aim_smooth, 1, 20, 1, ""),
            choice_item(0, "TARGET BONE", &aim_bone_index, aim_bone_options(), 3),
            toggle_item(0, "TEAM CHECK", &aim_team_check),
            toggle_item(0, "VISIBLE ONLY", &aim_visible_only),
            toggle_item(0, "SHOW FOV CIRCLE", &fov_circle_enabled),
        });
    add(2, "fov_circle", "FOV_CIRCLE", "Draw the aim-assist field of view circle.",
        &fov_circle_enabled, 1, "0.2ms", nullptr, {
            range_item(0, "FOV RADIUS", &fov_radius, 40, 400, 10, " px"),
        });

    // [04] HUD
    add(3, "watermark", "WATERMARK", "Show real game FPS, ping and offsets timestamp.",
        &watermark, 1, "0.1ms", nullptr, {
            choice_item(0, "WM POSITION", &watermark_pos, watermark_pos_options(), 4),
            range_item(0, "WM OPACITY", &wm_opacity, 0, 100, 10, "%"),
            toggle_item(0, "WM PING", &watermark_ping),
            toggle_item(0, "WM SPEED", &watermark_speed),
            toggle_item(0, "WM TIME", &watermark_time),
            toggle_item(0, "WM VERSION", &watermark_version),
            toggle_item(0, "WM ONLY IN MENU", &watermark_only_menu),
            text_item(0, "WATERMARK TEXT"),
            choice_item(0, "WATERMARK COLOR", &watermark_color_index,
                        watermark_color_options(), 5),
        });
    add(3, "active_features", "HUD_STRIP", "Show a compact strip of enabled modules.",
        &show_active_features, 1, "0.1ms", nullptr, {});
    add(3, "fps_counter", "FPS_COUNTER", "Show real CS2 FPS in the watermark status line.",
        &show_fps, 1, "0.1ms", nullptr, {});
    add(3, "menu_panel", "MENU_PANEL", "Scale and dim the cheat console panel.",
        &menu_shadow, 1, "0.1ms", nullptr, {
            slider_item(0, "MENU SCALE", &menu_scale_index, menu_scale_options(), 5),
            range_item(0, "BG OPACITY", &bg_opacity, 5, 100, 5, "%"),
            toggle_item(0, "PANEL SHADOW", &menu_shadow),
        });

    // [05] LOADOUT
    {
        const skins::SkinWeaponInfo& sw = skins::skin_weapon(skin_weapon_index.load());
        add(4, "skin_changer", "SKIN_CHANGER",
            "Local weapon, knife and glove skins from the embedded catalog.",
            &skin_changer, 2, "0.4ms", nullptr, {
                toggle_item(0, "SKIN CHANGER", &skin_changer),
                choice_item(0, "WEAPON", &skin_weapon_index, skins::weapon_names(),
                            skins::kSkinWeaponCount),
                choice_item(0, "SKIN", &skin_index, sw.skin_names, sw.skin_count),
                range_item(0, "WEAR", &skin_wear_pct, 0, 100, 1, "%"),
                range_item(0, "PATTERN SEED", &skin_pattern_seed, 0, 1000, 1, ""),
                toggle_item(0, "STATTRACK", &skin_stattrak_enabled),
                range_item(0, "STATTRACK COUNT", &skin_stattrak_count, 0, 9999, 10, ""),
            });
    }

    // [06] CUSTOM
    add(5, "theme", "THEME", "Accent, glow, radius, typography and backdrop effects.",
        &vignette, 1, "0.1ms", nullptr, {
            choice_item(0, "ACCENT COLOR", &accent_index, accent_options(), 5),
            range_item(0, "GLOW INTENSITY", &glow_intensity, 0, 100, 5, "%"),
            toggle_item(0, "VIGNETTE", &vignette),
            range_item(0, "BORDER THICKNESS", &border_thickness, 1, 4, 1, " px"),
            range_item(0, "CORNER RADIUS", &corner_radius, 0, 20, 2, " px"),
            range_item(0, "FONT SIZE", &font_size, 10, 22, 1, " px"),
            range_item(0, "ANIMATION SPEED", &anim_speed, 50, 200, 25, "%"),
            toggle_item(0, "BLUR BACKGROUND", &blur_background),
        });
    add(5, "crt_fx", "CRT_FX", "Scanlines, terminal cursor and screen texture.",
        &menu_scanlines, 1, "0.1ms", nullptr, {
            range_item(0, "SCANLINE LEVEL", &scanline_intensity, 0, 100, 10, "%"),
            toggle_item(0, "TERMINAL CURSOR", &terminal_cursor),
        });
    add(5, "interface", "INTERFACE", "Keybind HUD and group collapse behaviour.",
        &show_keybinds, 1, "0.1ms", nullptr, {
            toggle_item(0, "SHOW KEYBINDS", &show_keybinds),
            toggle_item(0, "SECTION COLLAPSE", &section_collapse),
        });
    return out;
}



inline int max_tab_rows() {
    int counts[kTabCount] = {};
    for (const MenuItem& item : menu_items()) {
        if (item.tab >= 0 && item.tab < kTabCount) ++counts[item.tab];
    }
    int best = 0;
    for (int count : counts) {
        if (count > best) best = count;
    }
    return best;
}

inline int tab_row_count(int tab) {
    int count = 0;
    for (const MenuItem& item : menu_items()) {
        if (item.tab == tab) ++count;
    }
    return (count + 1) / 2;
}

inline int max_tab_layout_rows() {
    int best = 0;
    for (int tab = 0; tab < kTabCount; ++tab) {
        const int rows = section_collapsed[tab].load() ? 0 : tab_row_count(tab);
        if (rows > best) best = rows;
    }
    return best;
}

inline std::vector<int> tab_item_indices(int tab) {
    std::vector<int> indices;
    const std::vector<MenuItem> items = menu_items();
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (items[i].tab == tab) indices.push_back(static_cast<int>(i));
    }
    return indices;
}

// Checkbox glyph shown in front of a row.
inline const char* item_check_text(const MenuItem& item) {
    if (item.kind == ItemKind::Choice) return "[>]";
    if (item.kind == ItemKind::Slider || item.kind == ItemKind::Range) return "";
    if (item.kind == ItemKind::Text) return "[T]";
    if (item.kind == ItemKind::Action) return "[!]";
    if (item.kind == ItemKind::Header) return "";
    return item.value->load() ? "[x]" : "[ ]";
}

inline int clamp_range_index(const MenuItem& item, int value) {
    if (value < item.min_value) value = item.min_value;
    if (value > item.max_value) value = item.max_value;
    if (item.step > 1) {
        const int offset = (value - item.min_value) % item.step;
        if (offset != 0) value += (item.step - offset);
        if (value > item.max_value) value = item.max_value;
    }
    return value;
}

// Current option/value label for choice/slider/range rows.
inline std::string item_option_text(const MenuItem& item) {
    if (item.kind == ItemKind::Range && item.choice) {
        const int value = clamp_range_index(item, item.choice->load());
        return std::to_string(value) + item.unit;
    }
    if ((item.kind != ItemKind::Choice && item.kind != ItemKind::Slider) || !item.choice ||
        !item.options) {
        return std::string();
    }
    int index = item.choice->load();
    if (index < 0 || index >= item.option_count) index = 0;
    return item.options[index];
}

inline bool row_is_slider(const MenuItem& item) {
    return item.kind == ItemKind::Slider || item.kind == ItemKind::Range;
}

inline bool row_is_active(const MenuItem& item) {
    if (item.kind == ItemKind::Slider || item.kind == ItemKind::Range) return true;
    if (item.kind == ItemKind::Choice) return true;
    if (item.kind == ItemKind::Text) return true;
    if (item.kind == ItemKind::Action) return true;
    if (item.kind == ItemKind::Header) return false;
    return item.value && item.value->load();
}

// Slider fraction (0..1) for the current value.
inline double item_slider_fraction(const MenuItem& item) {
    if (item.kind == ItemKind::Range && item.choice) {
        const int span = item.max_value - item.min_value;
        if (span <= 0) return 0.0;
        const int value = clamp_range_index(item, item.choice->load());
        return static_cast<double>(value - item.min_value) / static_cast<double>(span);
    }
    if (!item.choice || item.option_count <= 1) return 0.0;
    int index = item.choice->load();
    index = index < 0 ? 0 : (index >= item.option_count ? item.option_count - 1 : index);
    return static_cast<double>(index) / static_cast<double>(item.option_count - 1);
}

// Sets a slider/range item from a 0..1 fraction (works with filtered/search lists).
inline bool set_item_fraction(MenuItem item, double fraction) {
    if (fraction < 0.0) return false;
    if (fraction > 1.0) fraction = 1.0;
    if (item.kind == ItemKind::Range && item.choice) {
        const double raw = item.min_value + fraction * (item.max_value - item.min_value);
        const double stepped =
            std::round((raw - item.min_value) / std::max(1, item.step)) * std::max(1, item.step) +
            item.min_value;
        item.choice->store(clamp_range_index(item, static_cast<int>(std::lround(stepped))));
        return true;
    }
    if (item.kind != ItemKind::Slider || !item.choice || item.option_count <= 1) return false;
    const int index = static_cast<int>(std::lround(fraction * (item.option_count - 1)));
    item.choice->store(std::clamp(index, 0, item.option_count - 1));
    return true;
}

// Applies a click to an item (flip toggle / cycle choice).
inline bool activate_item(MenuItem item) {
    if (item.kind == ItemKind::Header) return false;
    if (item.kind == ItemKind::Choice && item.choice) {
        int value = item.choice->load();
        if (value < 0 || value >= item.option_count) value = 0;
        item.choice->store((value + 1) % item.option_count);
        return true;
    }
    if (item.value) {
        item.value->store(!item.value->load());
        return true;
    }
    return false;
}

// Disabled/dimmed rows (dependent sub-settings).
inline bool item_is_dimmed(const MenuItem& item) {
    if (item.label && std::string(item.label) == "SCANLINE LEVEL") {
        return !menu_scanlines.load();
    }
    return false;
}

// Sets a slider/range row from a 0..1 fraction (used while dragging).
inline bool set_tab_row_fraction(int tab, int row, double fraction) {
    if (row < 0 || fraction < 0.0) return false;
    const std::vector<int> indices = tab_item_indices(tab);
    if (row >= static_cast<int>(indices.size())) return false;
    std::vector<MenuItem> items = menu_items();
    return set_item_fraction(items[static_cast<std::size_t>(indices[static_cast<std::size_t>(row)])],
                             fraction);
}

// Legacy name.
inline bool set_tab_row_ratio(int tab, int row, double fraction) {
    return set_tab_row_fraction(tab, row, fraction);
}

// Left click on a row: flips a toggle or cycles a choice.
inline bool activate_tab_row(int tab, int row) {
    if (row < 0) return false;
    const std::vector<int> indices = tab_item_indices(tab);
    if (row >= static_cast<int>(indices.size())) return false;
    std::vector<MenuItem> items = menu_items();
    return activate_item(items[static_cast<std::size_t>(indices[static_cast<std::size_t>(row)])]);
}

inline bool toggle_tab_row(int tab, int row) { return activate_tab_row(tab, row); }

inline int current_tab() {
    const int tab = active_tab.load();
    return tab >= 0 && tab < kUiTabCount ? tab : 0;
}

// Menu / HUD scale as a multiplier (1.0 = 100%).
inline int menu_scale_percent() {
    int index = menu_scale_index.load();
    if (index < 0 || index > 4) index = 1;
    return 75 + index * 25;
}

inline double menu_scale() {
    return static_cast<double>(menu_scale_percent()) / 100.0;
}

// Font size multiplier relative to the default 13 px mono size.
inline double font_factor() {
    int size = font_size.load();
    if (size < 10) size = 10;
    if (size > 22) size = 22;
    return static_cast<double>(size) / 13.0;
}

// Overall / watermark opacity 0..1.
inline double window_opacity() {
    int pct = wm_opacity.load();
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    return static_cast<double>(pct) / 100.0;
}

inline double watermark_opacity() { return window_opacity(); }

// Menu panel background opacity 0..1.
inline double background_opacity() {
    int pct = bg_opacity.load();
    if (pct < 5) pct = 5;
    if (pct > 100) pct = 100;
    return static_cast<double>(pct) / 100.0;
}

inline double glow_factor() {
    int pct = glow_intensity.load();
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    return static_cast<double>(pct) / 100.0;
}

inline double scanline_factor() {
    int pct = scanline_intensity.load();
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    return static_cast<double>(pct) / 100.0;
}

inline double animation_speed() {
    int pct = anim_speed.load();
    if (pct < 50) pct = 50;
    if (pct > 200) pct = 200;
    return static_cast<double>(pct) / 100.0;
}

inline int border_px() {
    int px = border_thickness.load();
    return std::clamp(px, 1, 4);
}

inline int corner_px() {
    int px = corner_radius.load();
    return std::clamp(px, 0, 20);
}


// ---------------------------------------------------------------------------
// Presets (MISC tab) and default reset
// ---------------------------------------------------------------------------
inline void apply_preset(int preset) {
    // Common baseline first.
    esp_enabled.store(true);
    esp_boxes.store(true);
    esp_health.store(true);
    esp_distance.store(true);
    names_enabled.store(true);
    weapons_enabled.store(true);
    skeleton_enabled.store(true);
    armor_enabled.store(true);
    head_circle_enabled.store(true);
    arrows_enabled.store(true);
    view_direction_enabled.store(true);
    dormant_check.store(true);
    dead_check.store(true);
    max_distance_m.store(500);
    esp_snaplines.store(false);
    skeleton_joints.store(false);
    visible_check.store(false);
    team_check.store(false);
    esp_thick.store(false);
    glow_enabled.store(true);
    glow_intensity_pct.store(70);
    glow_pulse_pct.store(60);
    if (preset == 0) { // Legit: compact, clear, team-safe
        skeleton_enabled.store(false);
        arrows_enabled.store(false);
        view_direction_enabled.store(false);
        team_check.store(true);
        max_distance_m.store(250);
        box_thickness_px.store(2);
        box_style_index.store(0);
        name_font_px.store(11);
        glow_intensity_pct.store(35);
    } else if (preset == 1) { // Rage: maximum info
        esp_snaplines.store(true);
        skeleton_joints.store(true);
        esp_thick.store(true);
        team_check.store(false);
        max_distance_m.store(1000);
        box_thickness_px.store(3);
        glow_intensity_pct.store(90);
        glow_layers_count.store(12);
    } else { // HvH: everything visible, no team filtering
        esp_snaplines.store(true);
        skeleton_joints.store(true);
        esp_thick.store(true);
        team_check.store(false);
        visible_check.store(false);
        max_distance_m.store(1000);
        box_thickness_px.store(3);
        box_style_index.store(3);
        glow_intensity_pct.store(100);
        glow_layers_count.store(14);
        glow_spread_px.store(6);
    }
    const char* names[3] = {"legit", "rage", "hvh"};
    push_event(std::string("preset applied: ") + names[std::clamp(preset, 0, 2)]);
}

inline void reset_setting_defaults() {
    esp_enabled.store(true);
    esp_boxes.store(true);
    esp_health.store(true);
    esp_distance.store(true);
    esp_snaplines.store(false);
    esp_teammates.store(false);
    esp_accents.store(true);
    esp_head_marker.store(false);
    esp_crosshair.store(false);
    esp_thick.store(false);
    box_style_index.store(0);
    box_thickness_px.store(2);
    box_radius_px.store(3);
    box_fill_pct.store(8);
    box_color_index.store(0);
    box_opacity_pct.store(100);
    glow_enabled.store(true);
    glow_intensity_pct.store(70);
    glow_layers_count.store(10);
    glow_spread_px.store(4);
    glow_pulse_pct.store(60);
    glow_gradient.store(true);
    box_outline.store(true);
    esp_scanlines.store(false);
    health_position_index.store(0);
    health_width_px.store(4);
    health_show_number.store(true);
    health_color_mode_index.store(0);
    health_gradient.store(true);
    health_color_index.store(0);
    health_opacity_pct.store(100);
    armor_width_px.store(4);
    armor_show_number.store(false);
    armor_opacity_pct.store(100);
    name_color_index.store(0);
    name_opacity_pct.store(100);
    name_font_px.store(12);
    weapon_color_index.store(0);
    weapon_opacity_pct.store(100);
    distance_format_index.store(0);
    distance_color_index.store(0);
    distance_opacity_pct.store(100);
    skeleton_thickness_px.store(2);
    skeleton_color_index.store(0);
    skeleton_opacity_pct.store(95);
    head_circle_enabled.store(true);
    head_radius_px.store(7);
    head_thickness_px.store(2);
    head_color_index.store(0);
    head_opacity_pct.store(100);
    snapline_origin_index.store(0);
    snapline_color_index.store(0);
    snapline_opacity_pct.store(85);
    arrows_size_px.store(12);
    arrow_color_index.store(0);
    arrows_opacity_pct.store(100);
    arrows_show_distance.store(true);
    view_length.store(100);
    view_color_index.store(0);
    view_opacity_pct.store(85);
    team_check.store(false);
    dormant_check.store(true);
    dead_check.store(true);
    max_distance_m.store(500);
    stream_proof.store(false);
    fade_ms.store(200);
    anim_speed_pct.store(100);
    skeleton_enabled.store(true);
    skeleton_joints.store(false);
    armor_enabled.store(true);
    names_enabled.store(true);
    weapons_enabled.store(true);
    arrows_enabled.store(true);
    visible_check.store(false);
    view_direction_enabled.store(false);
    fov_circle_enabled.store(false);
    aim_enabled.store(false);
    aim_key_index.store(0);
    aim_smooth.store(4);
    aim_bone_index.store(0);
    aim_team_check.store(true);
    aim_visible_only.store(true);
    key_panel.store(false);
    speedometer.store(false);
    watermark.store(true);
    watermark_ping.store(true);
    watermark_speed.store(true);
    watermark_time.store(true);
    watermark_version.store(false);
    show_active_features.store(true);
    show_fps.store(true);
    watermark_pos.store(0);
    wm_opacity.store(90);
    watermark_color_index.store(0);
    show_keybinds.store(true);
    skin_changer.store(false);
    skin_weapon_index.store(0);
    skin_index.store(0);
    skin_wear_pct.store(0);
    skin_pattern_seed.store(0);
    skin_stattrak_enabled.store(false);
    skin_stattrak_count.store(1);
    push_event("settings reset to defaults");
}

inline void apply_ui_profile(int index) {
    if (index == 0) apply_preset(0);
    else if (index == 1) apply_preset(1);
    else if (index == 2) apply_preset(2);
    else if (index == 3) reset_setting_defaults();
    else {
        reset_setting_defaults();
        stream_proof.store(true);
        watermark_only_menu.store(true);
        esp_enabled.store(true);
        esp_boxes.store(true);
        esp_health.store(true);
        names_enabled.store(true);
        weapons_enabled.store(true);
        arrows_enabled.store(true);
        push_event("profile_05 applied: stream-safe");
    }
}

} // namespace cfg
