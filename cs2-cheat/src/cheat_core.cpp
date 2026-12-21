#include "cheat_core.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "config.h"
#include "features/aimbot.h"
#include "features/esp.h"
#include "features/skin_changer.h"
#include "memory/memory.h"
#include "offsets/codec.h"
#include "offsets/offsets.h"
#include "offsets/updater.h"
#include "render/overlay.h"

namespace cheat {

namespace {

std::atomic<bool> g_stop{false};
std::atomic<bool> g_log_to_file{false};
std::mutex g_log_mutex;
std::string g_offsets_time = "not loaded";
bool g_offsets_cached = false;
bool g_api_ok = false;

void log_line(bool console, const char* tag, const std::string& text) {
    if (console) {
        std::cout << "[" << tag << "] " << text << std::endl;
    }
    if (g_log_to_file.load()) {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        const std::string offsets_path = offsets::codec::default_offsets_path();
        const std::size_t slash = offsets_path.find_last_of('/');
        const std::string data_dir = slash == std::string::npos ? "." : offsets_path.substr(0, slash);
        const std::string log_path = data_dir + "/cheat.log";
        offsets::codec::ensure_parent_dir(log_path);
        std::ofstream file(log_path, std::ios::app);
        if (file) {
            file << "[" << tag << "] " << text << "\n";
            file.flush();
        }
    }
}

bool load_cached_offsets(std::string& error) {
    std::string text;
    offsets::Snapshot snapshot;
    const std::string path = offsets::codec::default_offsets_path();
    if (!offsets::codec::read_file(path, text, &error)) return false;
    if (!offsets::codec::deserialize(text, snapshot, &error)) return false;
    if (!offsets::validate_snapshot(snapshot, &error)) return false;
    offsets::apply(snapshot);
    g_offsets_time = snapshot.dump_time.empty() ? "unknown" : snapshot.dump_time;
    g_offsets_cached = true;
    return true;
}

void print_offsets() {
    std::cout << std::hex
              << "dwEntityList=0x" << offsets::dwEntityList
              << " dwLocalPlayerController=0x" << offsets::dwLocalPlayerController
              << " dwLocalPlayerPawn=0x" << offsets::dwLocalPlayerPawn
              << " dwViewMatrix=0x" << offsets::dwViewMatrix
              << " m_iHealth=0x" << offsets::m_iHealth
              << " m_iTeamNum=0x" << offsets::m_iTeamNum
              << " m_hPlayerPawn=0x" << offsets::m_hPlayerPawn
              << " m_pGameSceneNode=0x" << offsets::m_pGameSceneNode
              << " m_vecAbsOrigin=0x" << offsets::m_vecAbsOrigin
              << std::dec << "\n";
}

bool refresh_offsets(bool console) {
    log_line(console, " .. ", "checking cs2-dumper for offset updates...");
    const updater::UpdateResult refreshed = updater::update_offsets();
    if (refreshed.ok) {
        log_line(console, " OK ", std::string(refreshed.changed ? "offsets updated: "
                                                               : "offsets up to date: ") +
                                  refreshed.dump_time);
        g_offsets_time = refreshed.dump_time.empty() ? "unknown" : refreshed.dump_time;
        g_offsets_cached = false;
        g_api_ok = true;
        cfg::push_event(refreshed.changed ? "offsets updated: " + g_offsets_time
                                          : "offsets up to date");
        if (console) print_offsets();
        return true;
    }

    g_api_ok = false;
    cfg::push_event("offsets API failed, using cache");
    log_line(console, " !! ", "dumper check failed (" + refreshed.error + "); using cached offsets");
    std::string error;
    if (!load_cached_offsets(error)) {
        cfg::push_event("no cached offsets");
        log_line(console, " !! ", "no cached offsets (" + error + ")");
        return false;
    }
    cfg::push_event("cached offsets loaded");
    log_line(console, " OK ", "loaded cached offsets from " + offsets::codec::default_offsets_path());
    if (console) print_offsets();
    return true;
}

std::string hex_value(std::uintptr_t value) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%llX", static_cast<unsigned long long>(value));
    return buf;
}

// ---------------------------------------------------------------------------
// Overlay settings persistence (flat JSON next to offsets.ini)
// ---------------------------------------------------------------------------
struct BoolField {
    const char* name;
    std::atomic<bool>* value;
};

struct IntField {
    const char* name;
    std::atomic<int>* value;
    int min;
    int max;
};

std::vector<BoolField> bool_fields() {
    return {
        {"esp_enabled", &cfg::esp_enabled},
        {"esp_boxes", &cfg::esp_boxes},
        {"esp_health", &cfg::esp_health},
        {"esp_distance", &cfg::esp_distance},
        {"esp_snaplines", &cfg::esp_snaplines},
        {"esp_teammates", &cfg::esp_teammates},
        {"esp_accents", &cfg::esp_accents},
        {"esp_head_marker", &cfg::esp_head_marker},
        {"esp_crosshair", &cfg::esp_crosshair},
        {"esp_thick", &cfg::esp_thick},
        {"glow_enabled", &cfg::glow_enabled},
        {"glow_gradient", &cfg::glow_gradient},
        {"box_outline", &cfg::box_outline},
        {"esp_scanlines", &cfg::esp_scanlines},
        {"health_show_number", &cfg::health_show_number},
        {"health_gradient", &cfg::health_gradient},
        {"armor_show_number", &cfg::armor_show_number},
        {"arrows_show_distance", &cfg::arrows_show_distance},
        {"team_check", &cfg::team_check},
        {"dormant_check", &cfg::dormant_check},
        {"dead_check", &cfg::dead_check},
        {"stream_proof", &cfg::stream_proof},
        {"head_circle_enabled", &cfg::head_circle_enabled},
        {"skeleton_enabled", &cfg::skeleton_enabled},
        {"skeleton_joints", &cfg::skeleton_joints},
        {"armor_enabled", &cfg::armor_enabled},
        {"names_enabled", &cfg::names_enabled},
        {"weapons_enabled", &cfg::weapons_enabled},
        {"arrows_enabled", &cfg::arrows_enabled},
        {"visible_check", &cfg::visible_check},
        {"view_direction_enabled", &cfg::view_direction_enabled},
        {"fov_circle_enabled", &cfg::fov_circle_enabled},
        {"aim_enabled", &cfg::aim_enabled},
        {"aim_team_check", &cfg::aim_team_check},
        {"aim_visible_only", &cfg::aim_visible_only},
        {"key_panel", &cfg::key_panel},
        {"speedometer", &cfg::speedometer},
        {"watermark", &cfg::watermark},
        {"watermark_ping", &cfg::watermark_ping},
        {"watermark_speed", &cfg::watermark_speed},
        {"watermark_time", &cfg::watermark_time},
        {"watermark_version", &cfg::watermark_version},
        {"watermark_only_menu", &cfg::watermark_only_menu},
        {"show_active_features", &cfg::show_active_features},
        {"show_fps", &cfg::show_fps},
        {"menu_scanlines", &cfg::menu_scanlines},
        {"menu_shadow", &cfg::menu_shadow},
        {"vignette", &cfg::vignette},
        {"show_keybinds", &cfg::show_keybinds},
        {"terminal_cursor", &cfg::terminal_cursor},
        {"section_collapse", &cfg::section_collapse},
        {"blur_background", &cfg::blur_background},
        {"skin_changer", &cfg::skin_changer},
        {"skin_stattrak_enabled", &cfg::skin_stattrak_enabled},
        {"collapsed_0", &cfg::section_collapsed[0]},
        {"collapsed_1", &cfg::section_collapsed[1]},
        {"collapsed_2", &cfg::section_collapsed[2]},
        {"collapsed_3", &cfg::section_collapsed[3]},
        {"collapsed_4", &cfg::section_collapsed[4]},
        {"collapsed_5", &cfg::section_collapsed[5]},
        {"collapsed_6", &cfg::section_collapsed[6]},
        {"collapsed_7", &cfg::section_collapsed[7]},
        {"collapsed_8", &cfg::section_collapsed[8]},
        {"card_open_0", &cfg::ui_card_open[0]},
        {"card_open_1", &cfg::ui_card_open[1]},
        {"card_open_2", &cfg::ui_card_open[2]},
        {"card_open_3", &cfg::ui_card_open[3]},
        {"card_open_4", &cfg::ui_card_open[4]},
        {"card_open_5", &cfg::ui_card_open[5]},
        {"card_open_6", &cfg::ui_card_open[6]},
        {"card_open_7", &cfg::ui_card_open[7]},
        {"card_open_8", &cfg::ui_card_open[8]},
        {"card_open_9", &cfg::ui_card_open[9]},
        {"card_open_10", &cfg::ui_card_open[10]},
        {"card_open_11", &cfg::ui_card_open[11]},
        {"card_open_12", &cfg::ui_card_open[12]},
        {"card_open_13", &cfg::ui_card_open[13]},
        {"card_open_14", &cfg::ui_card_open[14]},
        {"card_open_15", &cfg::ui_card_open[15]},
        {"card_open_16", &cfg::ui_card_open[16]},
        {"card_open_17", &cfg::ui_card_open[17]},
        {"card_open_18", &cfg::ui_card_open[18]},
        {"card_open_19", &cfg::ui_card_open[19]},
        {"card_open_20", &cfg::ui_card_open[20]},
        {"card_open_21", &cfg::ui_card_open[21]},
        {"card_open_22", &cfg::ui_card_open[22]},
        {"card_open_23", &cfg::ui_card_open[23]},
        {"card_open_24", &cfg::ui_card_open[24]},
        {"card_open_25", &cfg::ui_card_open[25]},
        {"card_open_26", &cfg::ui_card_open[26]},
        {"card_open_27", &cfg::ui_card_open[27]},
        {"card_open_28", &cfg::ui_card_open[28]},
        {"card_open_29", &cfg::ui_card_open[29]},
        {"card_open_30", &cfg::ui_card_open[30]},
        {"card_open_31", &cfg::ui_card_open[31]},
        {"group_open_0", &cfg::group_open[0]},
        {"group_open_1", &cfg::group_open[1]},
        {"group_open_2", &cfg::group_open[2]},
        {"group_open_3", &cfg::group_open[3]},
        {"group_open_4", &cfg::group_open[4]},
        {"group_open_5", &cfg::group_open[5]},
        {"group_open_6", &cfg::group_open[6]},
        {"group_open_7", &cfg::group_open[7]},
        {"group_open_8", &cfg::group_open[8]},
        {"group_open_9", &cfg::group_open[9]},
        {"group_open_10", &cfg::group_open[10]},
        {"group_open_11", &cfg::group_open[11]},
        {"group_open_12", &cfg::group_open[12]},
        {"group_open_13", &cfg::group_open[13]},
        {"group_open_14", &cfg::group_open[14]},
        {"group_open_15", &cfg::group_open[15]},
        {"group_open_16", &cfg::group_open[16]},
        {"group_open_17", &cfg::group_open[17]},
        {"group_open_18", &cfg::group_open[18]},
        {"group_open_19", &cfg::group_open[19]},
        {"group_open_20", &cfg::group_open[20]},
        {"group_open_21", &cfg::group_open[21]},
        {"group_open_22", &cfg::group_open[22]},
        {"group_open_23", &cfg::group_open[23]},
        {"group_open_24", &cfg::group_open[24]},
        {"group_open_25", &cfg::group_open[25]},
        {"group_open_26", &cfg::group_open[26]},
        {"group_open_27", &cfg::group_open[27]},
        {"group_open_28", &cfg::group_open[28]},
        {"group_open_29", &cfg::group_open[29]},
        {"group_open_30", &cfg::group_open[30]},
        {"group_open_31", &cfg::group_open[31]},
    };
}

std::vector<IntField> int_fields() {
    return {
        {"menu_scale_index", &cfg::menu_scale_index, 0, 4},
        {"watermark_pos", &cfg::watermark_pos, 0, 3},
        {"wm_opacity", &cfg::wm_opacity, 0, 100},
        {"bg_opacity", &cfg::bg_opacity, 5, 100},
        {"accent_index", &cfg::accent_index, 0, 4},
        {"glow_intensity", &cfg::glow_intensity, 0, 100},
        {"scanline_intensity", &cfg::scanline_intensity, 0, 100},
        {"border_thickness", &cfg::border_thickness, 1, 4},
        {"corner_radius", &cfg::corner_radius, 0, 20},
        {"font_size", &cfg::font_size, 10, 22},
        {"anim_speed", &cfg::anim_speed, 50, 200},
        {"watermark_color_index", &cfg::watermark_color_index, 0, 4},
        {"fov_radius", &cfg::fov_radius, 40, 400},
        {"aim_key_index", &cfg::aim_key_index, 0, 2},
        {"aim_smooth", &cfg::aim_smooth, 1, 20},
        {"aim_bone_index", &cfg::aim_bone_index, 0, 2},
        {"skin_weapon_index", &cfg::skin_weapon_index, 0, skins::kSkinWeaponCount - 1},
        {"skin_index", &cfg::skin_index, 0, 255},
        {"skin_wear_pct", &cfg::skin_wear_pct, 0, 100},
        {"skin_pattern_seed", &cfg::skin_pattern_seed, 0, 1000},
        {"skin_stattrak_count", &cfg::skin_stattrak_count, 0, 9999},
        {"box_style_index", &cfg::box_style_index, 0, 3},
        {"box_thickness_px", &cfg::box_thickness_px, 1, 5},
        {"box_radius_px", &cfg::box_radius_px, 0, 12},
        {"box_fill_pct", &cfg::box_fill_pct, 0, 50},
        {"box_color_index", &cfg::box_color_index, 0, 5},
        {"box_opacity_pct", &cfg::box_opacity_pct, 10, 100},
        {"glow_intensity_pct", &cfg::glow_intensity_pct, 0, 100},
        {"glow_layers_count", &cfg::glow_layers_count, 4, 16},
        {"glow_spread_px", &cfg::glow_spread_px, 0, 12},
        {"glow_pulse_pct", &cfg::glow_pulse_pct, 0, 100},
        {"health_position_index", &cfg::health_position_index, 0, 3},
        {"health_width_px", &cfg::health_width_px, 2, 12},
        {"health_color_mode_index", &cfg::health_color_mode_index, 0, 1},
        {"health_color_index", &cfg::health_color_index, 0, 5},
        {"health_opacity_pct", &cfg::health_opacity_pct, 10, 100},
        {"armor_width_px", &cfg::armor_width_px, 2, 12},
        {"armor_opacity_pct", &cfg::armor_opacity_pct, 10, 100},
        {"name_color_index", &cfg::name_color_index, 0, 5},
        {"name_opacity_pct", &cfg::name_opacity_pct, 10, 100},
        {"name_font_px", &cfg::name_font_px, 9, 22},
        {"weapon_color_index", &cfg::weapon_color_index, 0, 5},
        {"weapon_opacity_pct", &cfg::weapon_opacity_pct, 10, 100},
        {"distance_format_index", &cfg::distance_format_index, 0, 1},
        {"distance_color_index", &cfg::distance_color_index, 0, 5},
        {"distance_opacity_pct", &cfg::distance_opacity_pct, 10, 100},
        {"skeleton_thickness_px", &cfg::skeleton_thickness_px, 1, 5},
        {"skeleton_color_index", &cfg::skeleton_color_index, 0, 5},
        {"skeleton_opacity_pct", &cfg::skeleton_opacity_pct, 10, 100},
        {"head_radius_px", &cfg::head_radius_px, 4, 20},
        {"head_thickness_px", &cfg::head_thickness_px, 1, 5},
        {"head_color_index", &cfg::head_color_index, 0, 5},
        {"head_opacity_pct", &cfg::head_opacity_pct, 10, 100},
        {"snapline_origin_index", &cfg::snapline_origin_index, 0, 1},
        {"snapline_color_index", &cfg::snapline_color_index, 0, 5},
        {"snapline_opacity_pct", &cfg::snapline_opacity_pct, 10, 100},
        {"arrows_size_px", &cfg::arrows_size_px, 6, 30},
        {"arrow_color_index", &cfg::arrow_color_index, 0, 5},
        {"arrows_opacity_pct", &cfg::arrows_opacity_pct, 10, 100},
        {"view_length", &cfg::view_length, 30, 250},
        {"view_color_index", &cfg::view_color_index, 0, 5},
        {"view_opacity_pct", &cfg::view_opacity_pct, 10, 100},
        {"max_distance_m", &cfg::max_distance_m, 50, 1000},
        {"fade_ms", &cfg::fade_ms, 50, 1000},
        {"anim_speed_pct", &cfg::anim_speed_pct, 50, 200},
        {"menu_w", &cfg::menu_w, -1, 100000},
        {"menu_h", &cfg::menu_h, -1, 100000},
        {"menu_pos_x", &cfg::menu_pos_x, -1, 100000},
        {"menu_pos_y", &cfg::menu_pos_y, -1, 100000},
    };
}

std::string overlay_config_path() {
    const std::string offsets_path = offsets::codec::default_offsets_path();
    const std::size_t slash = offsets_path.find_last_of('/');
    const std::string dir = slash == std::string::npos ? "." : offsets_path.substr(0, slash);
    return dir + "/overlay.json";
}

std::string json_escape(const std::string& in) {
    std::string out;
    for (char ch : in) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += ch;
        } else if (c >= 0x20) {
            out += ch;
        }
    }
    return out;
}

std::string json_unescape(const std::string& in) {
    std::string out;
    for (std::size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '\\' && i + 1 < in.size()) {
            ++i;
            out += in[i];
        } else {
            out += in[i];
        }
    }
    return out;
}

std::string serialize_config() {
    std::vector<std::string> fields;
    fields.push_back("\"version\": 2");
    for (const BoolField& field : bool_fields()) {
        fields.push_back("\"" + std::string(field.name) + "\": " +
                         (field.value->load() ? "true" : "false"));
    }
    for (const IntField& field : int_fields()) {
        fields.push_back("\"" + std::string(field.name) + "\": " +
                         std::to_string(field.value->load()));
    }
    fields.push_back("\"watermark_text\": \"" + json_escape(cfg::watermark_text()) + "\"");
    std::string out = "{\n";
    for (std::size_t i = 0; i < fields.size(); ++i) {
        out += "  " + fields[i] + (i + 1 < fields.size() ? ",\n" : "\n");
    }
    out += "}\n";
    return out;
}

bool json_flat_get(const std::string& text, const std::string& key, std::string& value) {
    const std::string needle = "\"" + key + "\"";
    std::size_t pos = text.find(needle);
    if (pos == std::string::npos) return false;
    pos = text.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) ++pos;
    if (pos >= text.size()) return false;
    if (text[pos] == '"') {
        ++pos;
        const std::size_t end = text.find('"', pos);
        if (end == std::string::npos) return false;
        value = text.substr(pos, end - pos);
        return true;
    }
    const std::size_t start = pos;
    while (pos < text.size() && text[pos] != ',' && text[pos] != '}' &&
           !std::isspace(static_cast<unsigned char>(text[pos]))) {
        ++pos;
    }
    value = text.substr(start, pos - start);
    return !value.empty();
}

void load_overlay_config() {
    std::ifstream file(overlay_config_path());
    if (!file) return;
    std::string text((std::istreambuf_iterator<char>(file)),
                     std::istreambuf_iterator<char>());
    std::string raw;
    for (const BoolField& field : bool_fields()) {
        if (!json_flat_get(text, field.name, raw)) continue;
        field.value->store(raw == "true" || raw == "1");
    }
    for (const IntField& field : int_fields()) {
        if (!json_flat_get(text, field.name, raw)) continue;
        char* end = nullptr;
        const long parsed = std::strtol(raw.c_str(), &end, 10);
        if (end == raw.c_str()) continue;
        int value = static_cast<int>(parsed);
        if (value < field.min) value = field.min;
        if (value > field.max) value = field.max;
        field.value->store(value);
    }
    if (json_flat_get(text, "watermark_text", raw)) {
        cfg::set_watermark_text(json_unescape(raw));
    }
}

bool save_overlay_config() {
    const std::string path = overlay_config_path();
    offsets::codec::ensure_parent_dir(path);
    const std::string tmp = path + ".tmp";
    {
        std::ofstream file(tmp, std::ios::trunc);
        if (!file) return false;
        file << serialize_config();
        if (!file) return false;
    }
    return std::rename(tmp.c_str(), path.c_str()) == 0;
}

} // namespace

void request_stop() {
    g_stop.store(true);
}

bool stop_requested() {
    return g_stop.load();
}

int run(const Options& options) {
    g_stop.store(false);
    g_log_to_file.store(options.log_to_file);
    load_overlay_config();

    if (options.force_update) {
        const updater::UpdateResult result = updater::update_offsets();
        if (!result.ok) {
            std::cerr << "offset update failed: " << result.error << "\n";
            return 1;
        }
        std::cout << result.message << "\n";
        return 0;
    }

    memory::Memory mem;
    bool attached = false;
    if (options.pid != 0) {
        attached = mem.attach_pid(options.pid);
    } else {
        attached = mem.attach("cs2");
    }

    if (!attached) {
        log_line(options.console, " !! ", "cs2 process not found (or access denied)");
        return 1;
    }

    log_line(options.console, " OK ", "attached to cs2 pid " + std::to_string(mem.pid()));
    cfg::push_event("injected into cs2 pid " + std::to_string(mem.pid()));

    // The in-game overlay (ESP + menu) opens automatically right after the
    // injection, before the network offset check finishes.
    render::OverlayFrame initial;
    initial.pid = static_cast<int>(mem.pid());
    initial.status = "syncing offsets";
    render::render_frame(initial);
    const bool overlay_ok = render::initialize_overlay();
    log_line(options.console, " .. ",
             std::string("overlay init: ") + (overlay_ok ? "ok (external helper mode)" : "unavailable"));
    log_line(options.console, " .. ",
             std::string("config flags: skin_changer=") + (cfg::skin_changer.load() ? "1" : "0") +
                 " aim_enabled=" + (cfg::aim_enabled.load() ? "1" : "0") +
                 " esp_enabled=" + (cfg::esp_enabled.load() ? "1" : "0"));

    // Attach first so the injector gets fast feedback; offsets can take a
    // moment to refresh over the network.
    refresh_offsets(options.console);

    std::uintptr_t client = mem.module_base("client.dll");
    if (client != 0) {
        log_line(options.console, " OK ", "client.dll base " + hex_value(client));
    } else {
        log_line(options.console, " !! ", "client.dll not mapped yet (waiting in game)");
    }

    // Keep the cheat alive while the game is running. The DLL stays loaded
    // inside cs2.exe; the Linux build runs as a helper process attached to
    // the Proton/Wine target.
    bool announced = false;
    std::string saved_config = serialize_config();
    std::string pending_config = saved_config;
    auto pending_since = std::chrono::steady_clock::now();
    bool skin_changer_active = false;
    // Game FPS estimator: delta of CGlobalVarsBase::m_nFrameCount (+0x04).
    std::uintptr_t fps_globals = 0;
    std::uint32_t fps_last_count = 0;
    auto fps_last_time = std::chrono::steady_clock::now();
    float game_fps_smoothed = -1.0f;
    auto game_fps_updated = fps_last_time;
    const auto start_time = std::chrono::steady_clock::now();
    while (!stop_requested() && !cfg::panic.load()) {
        if (!mem.is_alive()) break;
        if (skin_changer_active && !cfg::skin_changer.load()) {
            features::reset_skin_changer(mem);
            skin_changer_active = false;
        }

        if (client == 0) {
            client = mem.module_base("client.dll");
            if (client != 0) {
                log_line(options.console, " OK ", "client.dll base " + hex_value(client));
                cfg::push_event("client.dll mapped");
            }
        }

        render::OverlayFrame frame;
        frame.pid = static_cast<int>(mem.pid());

        bool have_local = false;
        int local_health = 0;
        int local_team = 0;
        int local_ping = -1;
        float game_fps = -1.0f;
        if (client != 0) {
            // Real CS2 frame rate: sample CGlobalVarsBase::m_nFrameCount
            // (+0x04) over a 0.5 s window (averaged, never overlay/menu FPS).
            // m_flFrameTime is not reliable (stale/fixed tick interval).
            const std::uintptr_t gv_rva =
                offsets::dwGlobalVars != 0 ? offsets::dwGlobalVars : 0x222AAD0;
            const auto now_fps = std::chrono::steady_clock::now();
            std::uintptr_t gv = 0;
            if (mem.read<std::uintptr_t>(client + gv_rva, gv) && gv > 0x10000 &&
                gv < 0x7FFFFFFFFFFFULL) {
                std::uint32_t frame_count = 0;
                if (mem.read<std::uint32_t>(gv + 0x4, frame_count)) {
                    if (gv != fps_globals) {
                        fps_globals = gv;
                        fps_last_count = frame_count;
                        fps_last_time = now_fps;
                        game_fps_smoothed = -1.0f;
                    } else {
                        const double elapsed =
                            std::chrono::duration<double>(now_fps - fps_last_time).count();
                        if (elapsed >= 0.5) {
                            const std::uint32_t delta = frame_count - fps_last_count;
                            fps_last_count = frame_count;
                            fps_last_time = now_fps;
                            if (delta > 0 && elapsed < 3.0) {
                                const float instant = std::clamp(
                                    static_cast<float>(delta / elapsed), 1.0f, 1000.0f);
                                game_fps_smoothed =
                                    game_fps_smoothed <= 0.0f
                                        ? instant
                                        : game_fps_smoothed * 0.45f + instant * 0.55f;
                                game_fps_updated = now_fps;
                            }
                        }
                    }
                }
            }
            if (game_fps_smoothed > 0.0f &&
                std::chrono::duration<double>(now_fps - game_fps_updated).count() <= 2.5) {
                game_fps = game_fps_smoothed;
            } else {
                game_fps = -1.0f;
                game_fps_smoothed = -1.0f;
            }

            // Local player ping (CCSPlayerController::m_iPing). A zero or
            // out-of-range value means "unavailable" -> render N/A, never "0".
            const std::uintptr_t ping_offset =
                offsets::m_iPing != 0 ? offsets::m_iPing : 0x838;
            std::uintptr_t controller = 0;
            local_ping = -1;
            if (offsets::dwLocalPlayerController != 0 &&
                mem.read<std::uintptr_t>(client + offsets::dwLocalPlayerController,
                                         controller) &&
                controller > 0x10000 && controller < 0x7FFFFFFFFFFFULL) {
                std::uint32_t ping = 0;
                if (mem.read<std::uint32_t>(controller + ping_offset, ping) &&
                    ping > 0u && ping <= 5000u) {
                    local_ping = static_cast<int>(ping);
                }
            }
            std::uintptr_t pawn = 0;
            if (mem.read<std::uintptr_t>(client + offsets::dwLocalPlayerPawn, pawn) &&
                pawn != 0) {
                have_local = true;
                mem.read<int>(pawn + offsets::m_iHealth, local_health);
                std::uint8_t team_byte = 0;
                mem.read<std::uint8_t>(pawn + offsets::m_iTeamNum, team_byte);
                local_team = static_cast<int>(team_byte);
                if (offsets::m_vecAbsVelocity != 0) {
                    float velocity[3] = {};
                    if (mem.read_raw(pawn + offsets::m_vecAbsVelocity, velocity,
                                     sizeof(velocity)) &&
                        std::isfinite(velocity[0]) && std::isfinite(velocity[1]) &&
                        std::isfinite(velocity[2])) {
                        frame.speed = std::sqrt(velocity[0] * velocity[0] +
                                                velocity[1] * velocity[1] +
                                                velocity[2] * velocity[2]);
                    }
                }
                if (cfg::skin_changer.load()) skin_changer_active = true;
                features::run_skin_changer(mem, client, pawn);
                if (!announced) {
                    announced = true;
                    log_line(options.console, " OK ",
                             "local player ready (health " + std::to_string(local_health) +
                                 ", team " + std::to_string(local_team) + ")");
                    cfg::push_event("local player ready");
                }

                int screen_w = 0;
                int screen_h = 0;
                render::screen_size(screen_w, screen_h);
                if (screen_w > 0 && screen_h > 0) {
                    features::EspInput input;
                    input.client_base = client;
                    input.local_pawn = pawn;
                    input.local_team = local_team;
                    input.screen_w = screen_w;
                    input.screen_h = screen_h;
                    features::collect_esp(mem, input, frame.boxes, frame.arrows);
                    if (cfg::aim_enabled.load() && local_health > 0 &&
                        features::aim_hold_key_down(cfg::aim_key_index.load())) {
                        features::AimInput aim;
                        aim.client_base = client;
                        aim.local_pawn = pawn;
                        aim.local_team = local_team;
                        aim.screen_w = screen_w;
                        aim.screen_h = screen_h;
                        features::run_aimbot(mem, aim);
                    }
                }
            }
        }

        frame.has_local = have_local;
        frame.local_health = local_health;
        frame.local_team = local_team;
        frame.ping = local_ping;
        frame.game_fps = game_fps;
        frame.entities = static_cast<int>(frame.boxes.size());
        frame.version = cfg::kVersion;
        frame.offsets_time = g_offsets_time;
        frame.offsets_cached = g_offsets_cached;
        frame.api_ok = g_api_ok;
        frame.uptime_s =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start_time)
                .count();

        int shown_boxes = 0;
        for (const render::EspBox& box : frame.boxes) {
            if (!box.teammate || cfg::esp_teammates.load()) ++shown_boxes;
        }
        if (client == 0) {
            frame.status = "waiting for client.dll";
        } else if (!have_local) {
            frame.status = "waiting for local player";
        } else {
            frame.status = std::to_string(local_health) + " hp // T" +
                           std::to_string(local_team) + " // ";
            if (!cfg::esp_enabled.load()) {
                frame.status += "esp off";
            } else {
                frame.status += std::to_string(shown_boxes) + " esp";
            }
        }
        render::render_frame(frame);

        // Persist menu/HUD changes (debounced so dragging is cheap).
        const std::string current_config = serialize_config();
        const auto now = std::chrono::steady_clock::now();
        if (current_config != pending_config) {
            pending_config = current_config;
            pending_since = now;
        } else if (pending_config != saved_config &&
                   now - pending_since >= std::chrono::milliseconds(400)) {
            if (save_overlay_config()) {
                saved_config = pending_config;
                cfg::push_event("config saved");
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
    if (pending_config != saved_config) save_overlay_config();
    if (skin_changer_active) features::reset_skin_changer(mem);

    if (cfg::panic.load()) {
        log_line(options.console, " !! ", "panic: cheat stopped and removed from cs2");
    } else {
        log_line(options.console, " .. ", "detaching from cs2");
    }
    render::shutdown_overlay();
    mem.detach();
    return 0;
}

} // namespace cheat
