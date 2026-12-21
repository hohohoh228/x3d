#include "features/aimbot.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "config.h"
#include "offsets/offsets.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <X11/Xlib.h>
#include <X11/keysym.h>
#endif

namespace features {

namespace {

// Fallback RVAs from cs2-dumper main (2026-12-08 19:37 UTC, build 14201).
// Runtime-updated values from offsets.ini / UPDATE take priority when set.
constexpr std::uintptr_t kDwEntityList = 0x27145B0;
constexpr std::uintptr_t kDwViewAngles = 0x2574BE8;
constexpr std::uintptr_t kDwCSGOInput = 0x2574560;
// CCSGOInput::m_angViewAngles (cs2-sdk.com/raw/engine/ccsgoinput.h, verified
// on build 2000914). pCSGOInput is the global pointer at client+dwCSGOInput.
constexpr std::uintptr_t kCCSGOInputViewAngles = 0x688;
constexpr std::uintptr_t kDwViewMatrix = 0x25643D0;
constexpr std::uintptr_t kM_hPlayerPawn = 0x92C;
constexpr std::uintptr_t kM_pGameSceneNode = 0x330;
constexpr std::uintptr_t kM_vecAbsOrigin = 0xC8;
constexpr std::uintptr_t kM_bDormant = 0x103;
constexpr std::uintptr_t kM_lifeState = 0x354;
constexpr std::uintptr_t kM_iHealth = 0x34C;
constexpr std::uintptr_t kM_iTeamNum = 0x3E7;
constexpr std::uintptr_t kM_bSpotted = 0x1EB8 + 0x8;
constexpr std::uintptr_t kM_flViewOffset = 0xF60;
constexpr std::uintptr_t kBoneArraySceneOffset = 0x140 + 0x80;
constexpr std::uintptr_t kBoneStride = 0x20;
constexpr float kPi = 3.14159265358979323846f;

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

bool valid_pointer(std::uintptr_t ptr) {
    return ptr >= 0x10000 && ptr < 0x00007FFFFFFFFFFFull;
}

std::uintptr_t rva_or(std::uintptr_t runtime_value, std::uintptr_t fallback) {
    return runtime_value != 0 ? runtime_value : fallback;
}

bool read_origin(const memory::Memory& mem, std::uintptr_t pawn, Vec3& out) {
    const std::uintptr_t scene_off = rva_or(offsets::m_pGameSceneNode, kM_pGameSceneNode);
    const std::uintptr_t origin_off = rva_or(offsets::m_vecAbsOrigin, kM_vecAbsOrigin);
    std::uintptr_t scene = 0;
    if (!mem.read(pawn + scene_off, scene) || !valid_pointer(scene)) return false;
    float xyz[3] = {};
    if (!mem.read_raw(scene + origin_off, xyz, sizeof(xyz))) return false;
    if (!std::isfinite(xyz[0]) || !std::isfinite(xyz[1]) || !std::isfinite(xyz[2])) return false;
    if (std::fabs(xyz[0]) > 100000.0f || std::fabs(xyz[1]) > 100000.0f ||
        std::fabs(xyz[2]) > 100000.0f) {
        return false;
    }
    out = Vec3{xyz[0], xyz[1], xyz[2]};
    return true;
}

bool read_bone(const memory::Memory& mem, std::uintptr_t pawn, int bone_index, Vec3& out) {
    if (bone_index < 0 || bone_index >= 24) return false;
    const std::uintptr_t scene_off = rva_or(offsets::m_pGameSceneNode, kM_pGameSceneNode);
    std::uintptr_t scene = 0;
    std::uintptr_t bone_array = 0;
    if (!mem.read(pawn + scene_off, scene) || !valid_pointer(scene)) return false;
    if (!mem.read(scene + kBoneArraySceneOffset, bone_array) || !valid_pointer(bone_array)) {
        return false;
    }
    float bone[3] = {};
    if (!mem.read_raw(bone_array + static_cast<std::uintptr_t>(bone_index) * kBoneStride, bone,
                      sizeof(bone))) {
        return false;
    }
    if (!std::isfinite(bone[0]) || !std::isfinite(bone[1]) || !std::isfinite(bone[2])) {
        return false;
    }
    out = Vec3{bone[0], bone[1], bone[2]};
    return true;
}

bool world_to_screen(const float matrix[16], const Vec3& pos, int screen_w, int screen_h,
                     float& sx, float& sy) {
    const float clip_x = matrix[0] * pos.x + matrix[1] * pos.y + matrix[2] * pos.z + matrix[3];
    const float clip_y = matrix[4] * pos.x + matrix[5] * pos.y + matrix[6] * pos.z + matrix[7];
    const float clip_w = matrix[12] * pos.x + matrix[13] * pos.y + matrix[14] * pos.z + matrix[15];
    if (clip_w < 0.01f) return false;
    sx = (static_cast<float>(screen_w) * 0.5f) * (1.0f + clip_x / clip_w);
    sy = (static_cast<float>(screen_h) * 0.5f) * (1.0f - clip_y / clip_w);
    return std::isfinite(sx) && std::isfinite(sy);
}

bool read_chunk(const memory::Memory& mem, std::uintptr_t list, int index,
                std::uintptr_t& chunk) {
    if (index < 0 || index > 0x7FFF) return false;
    std::uintptr_t value = 0;
    const std::uintptr_t slot =
        list + 0x10u + 8u * static_cast<std::uintptr_t>(index >> 9);
    if (!mem.read(slot, value) || !valid_pointer(value)) return false;
    chunk = value;
    return true;
}

bool read_entity_stride(const memory::Memory& mem, std::uintptr_t list, int index,
                        std::uintptr_t stride, std::uintptr_t& out) {
    std::uintptr_t chunk = 0;
    if (!read_chunk(mem, list, index, chunk)) return false;
    std::uintptr_t entity = 0;
    const std::uintptr_t slot =
        chunk + stride * static_cast<std::uintptr_t>(index & 0x1FF);
    if (!mem.read(slot, entity) || !valid_pointer(entity)) return false;
    out = entity;
    return true;
}

std::uintptr_t detect_stride(const memory::Memory& mem, std::uintptr_t list) {
    static constexpr std::uintptr_t kCandidates[] = {8, 0x78, 0x70, 0x80};
    const std::uintptr_t pawn_handle_off = rva_or(offsets::m_hPlayerPawn, kM_hPlayerPawn);
    for (std::uintptr_t stride : kCandidates) {
        for (int index = 1; index <= 64; ++index) {
            std::uintptr_t controller = 0;
            if (!read_entity_stride(mem, list, index, stride, controller)) continue;
            std::uint32_t handle = 0;
            if (!mem.read(controller + pawn_handle_off, handle) || handle == 0) continue;
            const int pawn_index = static_cast<int>(handle & 0x7FFF);
            if (pawn_index == 0) continue;
            std::uintptr_t pawn = 0;
            if (read_entity_stride(mem, list, pawn_index, stride, pawn)) return stride;
        }
    }
    return 0;
}

std::uintptr_t detect_stride_loose(const memory::Memory& mem, std::uintptr_t list) {
    static constexpr std::uintptr_t kCandidates[] = {8, 0x78, 0x70, 0x80};
    const std::uintptr_t health_off = rva_or(offsets::m_iHealth, kM_iHealth);
    const std::uintptr_t team_off = rva_or(offsets::m_iTeamNum, kM_iTeamNum);
    for (std::uintptr_t stride : kCandidates) {
        for (int index = 1; index <= 64; ++index) {
            std::uintptr_t entity = 0;
            if (!read_entity_stride(mem, list, index, stride, entity)) continue;
            int health = 0;
            if (!mem.read(entity + health_off, health) || health <= 0 || health > 1000) {
                continue;
            }
            std::uint8_t team = 0;
            if (!mem.read(entity + team_off, team) || team > 4) continue;
            Vec3 origin{};
            if (!read_origin(mem, entity, origin)) continue;
            return stride;
        }
    }
    return 0;
}

float normalize_angle(float angle) {
    while (angle > 180.0f) angle -= 360.0f;
    while (angle < -180.0f) angle += 360.0f;
    return angle;
}

int target_bone_index() {
    switch (std::clamp(cfg::aim_bone_index.load(), 0, 2)) {
        case 1: return 5; // neck
        case 2: return 4; // chest
        default: return 6; // head
    }
}

} // namespace

bool aim_hold_key_down(int key_index) {
#if defined(_WIN32)
    int vk = VK_MENU;
    if (key_index == 1) vk = VK_SHIFT;
    else if (key_index == 2) vk = VK_CONTROL;
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
#else
    static Display* dpy = nullptr;
    if (!dpy) dpy = XOpenDisplay(nullptr);
    if (!dpy) return false;
    KeySym sym = XK_Alt_L;
    if (key_index == 1) sym = XK_Shift_L;
    else if (key_index == 2) sym = XK_Control_L;
    const KeyCode code = XKeysymToKeycode(dpy, sym);
    if (code == 0) return false;
    char keys[32] = {};
    XQueryKeymap(dpy, keys);
    return (keys[code / 8] & (1 << (code % 8))) != 0;
#endif
}

AimResult run_aimbot(const memory::Memory& mem, const AimInput& in) {
    AimResult result;
    if (!cfg::aim_enabled.load()) return result;
    if (!mem.is_attached() || in.client_base == 0 || in.local_pawn == 0) return result;
    if (in.screen_w <= 0 || in.screen_h <= 0) return result;

    const int fov_px = std::clamp(cfg::fov_radius.load(), 10, 800);
    const std::uintptr_t health_off = rva_or(offsets::m_iHealth, kM_iHealth);
    int local_health = 0;
    if (!mem.read(in.local_pawn + health_off, local_health) || local_health <= 0) return result;

    float view_matrix[16] = {};
    const std::uintptr_t matrix_off = rva_or(offsets::dwViewMatrix, kDwViewMatrix);
    if (!mem.read_raw(in.client_base + matrix_off, view_matrix, sizeof(view_matrix))) return result;

    const std::uintptr_t angles_off = rva_or(offsets::dwViewAngles, kDwViewAngles);
    const std::uintptr_t angles_addr = in.client_base + angles_off;

    // Live view angles: prefer CCSGOInput::m_angViewAngles (the object the
    // input system actually reads/writes each frame), fall back to dwViewAngles.
    std::uintptr_t live_angles_addr = 0;
    const std::uintptr_t input_off = rva_or(offsets::dwCSGOInput, kDwCSGOInput);
    std::uintptr_t input_ptr = 0;
    if (mem.read(in.client_base + input_off, input_ptr) && valid_pointer(input_ptr)) {
        const std::uintptr_t candidate = input_ptr + kCCSGOInputViewAngles;
        float probe[3] = {};
        if (mem.read_raw(candidate, probe, sizeof(probe)) && std::isfinite(probe[0]) &&
            std::isfinite(probe[1]) && std::fabs(probe[0]) <= 360.0f &&
            std::fabs(probe[1]) <= 720.0f) {
            live_angles_addr = candidate;
        }
    }
    float current_angles[3] = {};
    bool have_angles = false;
    if (live_angles_addr != 0 && mem.read_raw(live_angles_addr, current_angles, sizeof(current_angles))) {
        have_angles = true;
    } else if (mem.read_raw(angles_addr, current_angles, sizeof(current_angles))) {
        have_angles = true;
    }
    if (!have_angles) return result;
    if (!std::isfinite(current_angles[0]) || !std::isfinite(current_angles[1])) return result;

    const std::uintptr_t list_off = rva_or(offsets::dwEntityList, kDwEntityList);
    std::uintptr_t list = 0;
    if (!mem.read(in.client_base + list_off, list) || !valid_pointer(list)) return result;
    std::uintptr_t stride = detect_stride(mem, list);
    if (stride == 0) stride = detect_stride_loose(mem, list);
    if (stride == 0) return result;

    Vec3 local_origin{};
    if (!read_origin(mem, in.local_pawn, local_origin)) return result;
    float view_offset[3] = {0.0f, 0.0f, 64.0f};
    if (!mem.read_raw(in.local_pawn + kM_flViewOffset, view_offset, sizeof(view_offset)) ||
        !std::isfinite(view_offset[0]) || !std::isfinite(view_offset[1]) ||
        !std::isfinite(view_offset[2])) {
        view_offset[0] = 0.0f;
        view_offset[1] = 0.0f;
        view_offset[2] = 64.0f;
    }
    const Vec3 eye{local_origin.x + view_offset[0], local_origin.y + view_offset[1],
                   local_origin.z + view_offset[2]};

    const std::uintptr_t handle_off = rva_or(offsets::m_hPlayerPawn, kM_hPlayerPawn);
    const std::uintptr_t team_off = rva_or(offsets::m_iTeamNum, kM_iTeamNum);
    const std::uintptr_t life_off = rva_or(offsets::m_lifeState, kM_lifeState);
    const std::uintptr_t dormant_off = rva_or(offsets::m_bDormant, kM_bDormant);
    const std::uintptr_t scene_off = rva_or(offsets::m_pGameSceneNode, kM_pGameSceneNode);
    const int bone_index = target_bone_index();
    const float max_dist_m = static_cast<float>(std::max(1, cfg::max_distance_m.load()));
    const float center_x = static_cast<float>(in.screen_w) * 0.5f;
    const float center_y = static_cast<float>(in.screen_h) * 0.5f;

    float best_fov = static_cast<float>(fov_px);
    bool found = false;
    Vec3 best_target{};

    for (int index = 1; index <= 64; ++index) {
        std::uintptr_t controller = 0;
        if (!read_entity_stride(mem, list, index, stride, controller)) continue;
        std::uint32_t handle = 0;
        if (!mem.read(controller + handle_off, handle) || handle == 0) continue;
        const int pawn_index = static_cast<int>(handle & 0x7FFF);
        if (pawn_index == 0) continue;
        std::uintptr_t pawn = 0;
        if (!read_entity_stride(mem, list, pawn_index, stride, pawn)) continue;
        if (pawn == in.local_pawn) continue;

        int health = 0;
        if (!mem.read(pawn + health_off, health) || health <= 0 || health > 1000) continue;
        std::uint8_t team_byte = 0;
        if (!mem.read(pawn + team_off, team_byte)) continue;
        const int team = static_cast<int>(team_byte);
        if (cfg::aim_team_check.load() && in.local_team != 0 && team == in.local_team) continue;

        {
            std::uint8_t life = 0;
            if (mem.read(pawn + life_off, life) && life != 0) continue;
        }
        if (cfg::dormant_check.load()) {
            std::uintptr_t scene = 0;
            if (mem.read(pawn + scene_off, scene) && valid_pointer(scene)) {
                std::uint8_t dormant = 0;
                if (mem.read(scene + dormant_off, dormant) && dormant != 0) continue;
            }
        }
        if (cfg::aim_visible_only.load()) {
            std::uint8_t spotted = 0;
            if (!mem.read(pawn + kM_bSpotted, spotted) || spotted == 0) continue;
        }

        Vec3 origin{};
        if (!read_origin(mem, pawn, origin)) continue;
        if (static_cast<float>(std::fabs(origin.x)) > 100000.0f) continue;
        const float dx0 = origin.x - local_origin.x;
        const float dy0 = origin.y - local_origin.y;
        const float dz0 = origin.z - local_origin.z;
        const float dist_m = std::sqrt(dx0 * dx0 + dy0 * dy0 + dz0 * dz0) * 0.0254f;
        if (dist_m > max_dist_m || dist_m < 0.05f) continue;

        Vec3 target = origin;
        if (!read_bone(mem, pawn, bone_index, target)) {
            const float z_offset = bone_index == 6 ? 64.0f : (bone_index == 5 ? 56.0f : 44.0f);
            target.z += z_offset;
        }

        float sx = 0.0f, sy = 0.0f;
        if (!world_to_screen(view_matrix, target, in.screen_w, in.screen_h, sx, sy)) continue;
        const float fov_dist = std::hypot(sx - center_x, sy - center_y);
        if (fov_dist > fov_px || fov_dist >= best_fov) continue;

        best_fov = fov_dist;
        best_target = target;
        result.target_pawn = pawn;
        found = true;
    }

    if (!found) return result;

    const float dx = best_target.x - eye.x;
    const float dy = best_target.y - eye.y;
    const float dz = best_target.z - eye.z;
    const float horizontal = std::hypot(dx, dy);
    if (horizontal < 1e-3f) return result;

    const float desired_yaw = std::atan2(dy, dx) * (180.0f / kPi);
    const float desired_pitch = -std::atan2(dz, horizontal) * (180.0f / kPi);
    result.target_yaw = desired_yaw;
    result.target_pitch = desired_pitch;
    result.aimed = true;

    const int smooth = std::clamp(cfg::aim_smooth.load(), 1, 20);
    const float t = 1.0f / static_cast<float>(smooth);
    const float yaw_delta = normalize_angle(desired_yaw - current_angles[1]);
    const float pitch_delta = desired_pitch - current_angles[0];
    float new_yaw = normalize_angle(current_angles[1] + yaw_delta * t);
    float new_pitch = std::clamp(current_angles[0] + pitch_delta * t, -89.0f, 89.0f);
    if (smooth == 1) {
        new_yaw = desired_yaw;
        new_pitch = std::clamp(desired_pitch, -89.0f, 89.0f);
    }
    const float out_angles[3] = {new_pitch, new_yaw, current_angles[2]};
    bool wrote = false;
    if (live_angles_addr != 0) {
        wrote |= mem.write_raw(live_angles_addr, out_angles, sizeof(out_angles));
    }
    if (angles_addr != live_angles_addr) {
        wrote |= mem.write_raw(angles_addr, out_angles, sizeof(out_angles));
    }
    result.wrote = wrote;
    return result;
}

} // namespace features
