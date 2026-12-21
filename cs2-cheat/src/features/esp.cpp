#include "features/esp.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

#include "config.h"
#include "offsets/offsets.h"

namespace features {

namespace {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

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

bool valid_pointer(std::uintptr_t ptr) {
    return ptr >= 0x10000 && ptr < 0x00007FFFFFFFFFFFull;
}

// Screen-space direction for an off-screen / behind-camera target.
bool arrow_direction(const float matrix[16], const Vec3& pos, float& dir_x, float& dir_y) {
    const float cx = matrix[0] * pos.x + matrix[1] * pos.y + matrix[2] * pos.z + matrix[3];
    const float cy = matrix[4] * pos.x + matrix[5] * pos.y + matrix[6] * pos.z + matrix[7];
    const float cw = matrix[12] * pos.x + matrix[13] * pos.y + matrix[14] * pos.z + matrix[15];
    if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(cw)) return false;
    const float denom = cw >= 0.01f ? cw : std::max(0.01f, std::fabs(cw));
    const float dx = cx / denom;
    const float dy = -(cy / denom);
    const float len = std::sqrt(dx * dx + dy * dy);
    if (!std::isfinite(len) || len < 1e-5f) {
        dir_x = 0.0f;
        dir_y = -1.0f;
        return true;
    }
    dir_x = dx / len;
    dir_y = dy / len;
    return true;
}

std::string read_player_name(const memory::Memory& mem, std::uintptr_t controller) {
    char raw[128] = {};
    if (controller == 0 || !mem.read_raw(controller + 0x6FC, raw, sizeof(raw))) {
        return std::string();
    }
    std::string out;
    for (std::size_t i = 0; i < sizeof(raw) && raw[i] != '\0'; ++i) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c >= 32 && c < 127) out.push_back(static_cast<char>(c));
        if (out.size() >= 32) break;
    }
    return out;
}

std::string weapon_name_for(int def_index) {
    switch (def_index) {
        case 1: return "DEAGLE";
        case 2: return "DUALIES";
        case 3: return "FIVE-SEVEN";
        case 4: return "GLOCK";
        case 7: return "AK-47";
        case 8: return "AUG";
        case 9: return "AWP";
        case 10: return "FAMAS";
        case 11: return "G3SG1";
        case 13: return "GALIL";
        case 14: return "M4A4";
        case 16: return "M4A1-S";
        case 17: return "MAC-10";
        case 19: return "P90";
        case 20: return "MAG-7";
        case 23: return "MP5-SD";
        case 24: return "UMP-45";
        case 25: return "XM1014";
        case 26: return "BIZON";
        case 27: return "MAG-7";
        case 28: return "NEGEV";
        case 29: return "SAWED-OFF";
        case 30: return "TEC-9";
        case 31: return "ZEUS";
        case 32: return "P2000";
        case 33: return "MP7";
        case 34: return "MP9";
        case 35: return "NOVA";
        case 36: return "P250";
        case 38: return "SCAR-20";
        case 39: return "SG 553";
        case 40: return "SSG 08";
        case 42:
        case 59: return "KNIFE";
        case 49: return "C4";
        case 60: return "M4A1-S";
        case 61: return "USP-S";
        case 63: return "CZ75";
        case 64: return "R8";
        default: return std::string();
    }
}

bool read_entity_stride(const memory::Memory& mem, std::uintptr_t list, int index,
                        std::uintptr_t stride, std::uintptr_t& out);

std::string read_active_weapon(const memory::Memory& mem, std::uintptr_t pawn,
                               std::uintptr_t list, std::uintptr_t stride) {
    std::uintptr_t services = 0;
    if (!mem.read(pawn + 0x12F0, services) || !valid_pointer(services)) return std::string();
    std::uint32_t handle = 0;
    if (!mem.read(services + 0x60, handle)) return std::string();
    const std::uintptr_t weapon_index = static_cast<std::uintptr_t>(handle & 0x7FFFu);
    if (weapon_index == 0) return std::string();
    std::uintptr_t weapon = 0;
    if (!read_entity_stride(mem, list, static_cast<int>(weapon_index), stride, weapon)) {
        return std::string();
    }
    std::uint16_t def_index = 0;
    if (!mem.read(weapon + 0x1BA, def_index)) return std::string();
    return weapon_name_for(static_cast<int>(def_index));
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

// CS2 has used both a flat pointer array and a strided entity-list entry
// layout depending on the game build. Detect whichever one this process uses
// by looking for a controller with a valid pawn handle.
std::uintptr_t detect_stride(const memory::Memory& mem, std::uintptr_t list) {
    if (offsets::m_hPlayerPawn == 0) return 0;
    static constexpr std::uintptr_t kCandidates[] = {8, 0x78, 0x70, 0x80};
    for (std::uintptr_t stride : kCandidates) {
        for (int index = 1; index <= 64; ++index) {
            std::uintptr_t controller = 0;
            if (!read_entity_stride(mem, list, index, stride, controller)) continue;
            std::uint32_t handle = 0;
            if (!mem.read(controller + offsets::m_hPlayerPawn, handle) || handle == 0) continue;
            const int pawn_index = static_cast<int>(handle & 0x7FFF);
            if (pawn_index == 0) continue;
            std::uintptr_t pawn = 0;
            if (read_entity_stride(mem, list, pawn_index, stride, pawn)) return stride;
        }
    }
    return 0;
}

bool read_origin(const memory::Memory& mem, std::uintptr_t pawn, Vec3& out) {
    if (offsets::m_pGameSceneNode == 0 || offsets::m_vecAbsOrigin == 0) return false;
    std::uintptr_t scene = 0;
    if (!mem.read(pawn + offsets::m_pGameSceneNode, scene) || !valid_pointer(scene)) {
        return false;
    }
    float xyz[3] = {};
    if (!mem.read_raw(scene + offsets::m_vecAbsOrigin, xyz, sizeof(xyz))) return false;
    if (!std::isfinite(xyz[0]) || !std::isfinite(xyz[1]) || !std::isfinite(xyz[2])) return false;
    if (std::fabs(xyz[0]) > 100000.0f || std::fabs(xyz[1]) > 100000.0f ||
        std::fabs(xyz[2]) > 100000.0f) {
        return false;
    }
    out = Vec3{xyz[0], xyz[1], xyz[2]};
    return true;
}

bool offset_ready() {
    return offsets::dwEntityList != 0 && offsets::dwViewMatrix != 0 &&
           offsets::m_iHealth != 0 && offsets::m_iTeamNum != 0 &&
           offsets::m_pGameSceneNode != 0 && offsets::m_vecAbsOrigin != 0;
}

// Loose stride detection that does not depend on controller/handle offsets:
// finds a stride where an entity-list entry looks like a live player pawn.
std::uintptr_t detect_stride_loose(const memory::Memory& mem, std::uintptr_t list) {
    static constexpr std::uintptr_t kCandidates[] = {8, 0x78, 0x70, 0x80};
    for (std::uintptr_t stride : kCandidates) {
        for (int index = 1; index <= 64; ++index) {
            std::uintptr_t entity = 0;
            if (!read_entity_stride(mem, list, index, stride, entity)) continue;
            int health = 0;
            if (!mem.read(entity + offsets::m_iHealth, health) || health <= 0 || health > 1000) {
                continue;
            }
            std::uint8_t team = 0;
            if (!mem.read(entity + offsets::m_iTeamNum, team) || team > 4) continue;
            Vec3 origin{};
            if (!read_origin(mem, entity, origin)) continue;
            return stride;
        }
    }
    return 0;
}

// Reads C_BaseEntity::m_pCollision -> CCollisionProperty::m_vecMins/m_vecMaxs
// (client_dll.hpp 2026-11-24: m_pCollision 0x340, m_vecMins 0x40, m_vecMaxs 0x4C).
bool read_collision_bounds(const memory::Memory& mem, std::uintptr_t pawn, Vec3& mins,
                           Vec3& maxs) {
    const std::uintptr_t collision_off =
        offsets::m_pCollision != 0 ? offsets::m_pCollision : 0x340;
    const std::uintptr_t mins_off = offsets::m_vecMins != 0 ? offsets::m_vecMins : 0x40;
    const std::uintptr_t maxs_off = offsets::m_vecMaxs != 0 ? offsets::m_vecMaxs : 0x4C;
    std::uintptr_t collision = 0;
    if (!mem.read(pawn + collision_off, collision) || !valid_pointer(collision)) return false;
    float lo[3] = {};
    float hi[3] = {};
    if (!mem.read_raw(collision + mins_off, lo, sizeof(lo)) ||
        !mem.read_raw(collision + maxs_off, hi, sizeof(hi))) {
        return false;
    }
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(lo[i]) || !std::isfinite(hi[i])) return false;
        if (std::fabs(lo[i]) > 256.0f || std::fabs(hi[i]) > 256.0f) return false;
        if (hi[i] <= lo[i]) return false;
    }
    mins = Vec3{lo[0], lo[1], lo[2]};
    maxs = Vec3{hi[0], hi[1], hi[2]};
    return true;
}

// Osiris-style BoundingBox: project the 8 corners of the collision OBB
// (m_vecMins/m_vecMaxs + origin, like C_BaseEntity::GetBoundingBox) and derive
// the on-screen rectangle from the projected hull. Corners are stored for the
// 3D / 3D-corners box styles.
bool project_player_obb(const float matrix[16], const Vec3& origin, const Vec3& local_mins,
                        const Vec3& local_maxs, int screen_w, int screen_h, float& min_x,
                        float& min_y, float& max_x, float& max_y,
                        std::array<render::BonePoint, 8>& corners) {
    const Vec3 mins{origin.x + local_mins.x, origin.y + local_mins.y, origin.z + local_mins.z};
    const Vec3 maxs{origin.x + local_maxs.x, origin.y + local_maxs.y, origin.z + local_maxs.z};
    min_x = min_y = 1.0e9f;
    max_x = max_y = -1.0e9f;
    for (int i = 0; i < 8; ++i) {
        const Vec3 point{(i & 1) ? maxs.x : mins.x, (i & 2) ? maxs.y : mins.y,
                         (i & 4) ? maxs.z : mins.z};
        float sx = 0.0f, sy = 0.0f;
        if (!world_to_screen(matrix, point, screen_w, screen_h, sx, sy)) return false;
        corners[static_cast<std::size_t>(i)] = render::BonePoint{sx, sy};
        min_x = std::min(min_x, sx);
        min_y = std::min(min_y, sy);
        max_x = std::max(max_x, sx);
        max_y = std::max(max_y, sy);
    }
    return true;
}

} // namespace

void collect_esp(const memory::Memory& mem, const EspInput& in,
                 std::vector<render::EspBox>& out,
                 std::vector<render::OffscreenArrow>& out_arrows) {
    out.clear();
    out_arrows.clear();
    if (!cfg::esp_enabled.load()) return;
    if (!mem.is_attached() || in.client_base == 0 || in.screen_w <= 0 || in.screen_h <= 0) {
        return;
    }
    if (!offset_ready()) return;

    float view_matrix[16] = {};
    if (!mem.read_raw(in.client_base + offsets::dwViewMatrix, view_matrix, sizeof(view_matrix))) {
        return;
    }

    std::uintptr_t list = 0;
    if (!mem.read(in.client_base + offsets::dwEntityList, list) || !valid_pointer(list)) return;
    std::uintptr_t stride = detect_stride(mem, list);
    if (stride == 0) stride = detect_stride_loose(mem, list);
    if (stride == 0) return;

    Vec3 local_origin{};
    const bool have_local_origin =
        in.local_pawn != 0 && read_origin(mem, in.local_pawn, local_origin);

    for (int index = 1; index <= 64; ++index) {
        std::uintptr_t controller = 0;
        if (!read_entity_stride(mem, list, index, stride, controller)) continue;

        std::uint32_t handle = 0;
        if (!mem.read(controller + offsets::m_hPlayerPawn, handle) || handle == 0) continue;
        const int pawn_index = static_cast<int>(handle & 0x7FFF);
        if (pawn_index == 0) continue;

        std::uintptr_t pawn = 0;
        if (!read_entity_stride(mem, list, pawn_index, stride, pawn)) continue;
        if (pawn == in.local_pawn) continue;

        bool is_dormant = false;
        if (offsets::m_bDormant != 0) {
            std::uintptr_t scene = 0;
            if (mem.read(pawn + offsets::m_pGameSceneNode, scene) && valid_pointer(scene)) {
                std::uint8_t dormant = 0;
                if (mem.read(scene + offsets::m_bDormant, dormant) && dormant != 0) {
                    is_dormant = true;
                }
            }
        }
        bool is_dead = false;
        if (offsets::m_lifeState != 0) {
            std::uint8_t life = 0;
            if (mem.read(pawn + offsets::m_lifeState, life) && life != 0) is_dead = true;
        }

        int health = 0;
        if (!mem.read(pawn + offsets::m_iHealth, health) || health <= 0 || health > 1000) {
            continue;
        }
        health = std::clamp(health, 0, 100);

        std::uint8_t team_byte = 0;
        mem.read(pawn + offsets::m_iTeamNum, team_byte);
        const int team = static_cast<int>(team_byte);
        const bool teammate = team != 0 && in.local_team != 0 && team == in.local_team;

        Vec3 origin{};
        if (!read_origin(mem, pawn, origin)) continue;

        float distance_m = 0.0f;
        if (have_local_origin) {
            const float dx = origin.x - local_origin.x;
            const float dy = origin.y - local_origin.y;
            const float dz = origin.z - local_origin.z;
            distance_m = std::sqrt(dx * dx + dy * dy + dz * dz) * 0.0254f;
        }
        if (cfg::max_distance_m.load() > 0 &&
            distance_m > static_cast<float>(cfg::max_distance_m.load())) {
            continue;
        }

        Vec3 head = origin;
        head.z += 72.0f;
        float feet_x = 0.0f, feet_y = 0.0f, head_x = 0.0f, head_y = 0.0f;
        const bool feet_ok = world_to_screen(view_matrix, origin, in.screen_w, in.screen_h,
                                             feet_x, feet_y);
        const bool head_ok = world_to_screen(view_matrix, head, in.screen_w, in.screen_h,
                                             head_x, head_y);

        std::array<render::BonePoint, 8> corners{};
        float min_x = 0.0f, min_y = 0.0f, max_x = 0.0f, max_y = 0.0f;
        Vec3 local_mins{-36.0f, -36.0f, 0.0f};
        Vec3 local_maxs{36.0f, 36.0f, 72.0f};
        read_collision_bounds(mem, pawn, local_mins, local_maxs);
        const bool corners_ok = project_player_obb(view_matrix, origin, local_mins, local_maxs,
                                                   in.screen_w, in.screen_h, min_x, min_y, max_x,
                                                   max_y, corners);

        float top = 0.0f, bottom = 0.0f, height = 0.0f, width = 0.0f, center_x = 0.0f;
        if (corners_ok) {
            top = min_y;
            bottom = max_y;
            height = bottom - top;
            width = std::max(6.0f, max_x - min_x);
            center_x = (min_x + max_x) * 0.5f;
        } else if (feet_ok && head_ok) {
            top = std::min(feet_y, head_y);
            bottom = std::max(feet_y, head_y);
            height = bottom - top;
            width = std::max(6.0f, height * 0.45f);
            center_x = (feet_x + head_x) * 0.5f;
        } else {
            float dx_dir = 0.0f, dy_dir = 0.0f;
            if (arrow_direction(view_matrix, origin, dx_dir, dy_dir)) {
                render::OffscreenArrow arrow;
                arrow.dir_x = dx_dir;
                arrow.dir_y = dy_dir;
                arrow.distance_m = distance_m;
                arrow.teammate = teammate;
                out_arrows.push_back(arrow);
            }
            continue;
        }
        if (height < 4.0f || height > static_cast<float>(in.screen_h) * 2.0f) continue;

        if (center_x + width * 0.5f < 0.0f || center_x - width * 0.5f > in.screen_w ||
            bottom < 0.0f || top > in.screen_h) {
            float dx_dir = 0.0f, dy_dir = 0.0f;
            if (arrow_direction(view_matrix, origin, dx_dir, dy_dir)) {
                render::OffscreenArrow arrow;
                arrow.dir_x = dx_dir;
                arrow.dir_y = dy_dir;
                arrow.distance_m = distance_m;
                arrow.teammate = teammate;
                out_arrows.push_back(arrow);
            }
            continue;
        }

        render::EspBox box;
        box.x = center_x - width * 0.5f;
        box.y = top;
        box.w = width;
        box.h = height;
        box.corners = corners;
        box.corners_valid = corners_ok;
        box.health = health;
        box.team = team;
        box.teammate = teammate;
        box.dormant = is_dormant;
        box.dead = is_dead;
        box.distance_m = distance_m;
        box.name = read_player_name(mem, controller);
        box.weapon = read_active_weapon(mem, pawn, list, stride);

        int armor = 0;
        if (mem.read(pawn + 0x1F00, armor)) box.armor = std::clamp(armor, 0, 100);

        std::uint8_t spotted = 0;
        bool spotted_ok = false;
        if (mem.read_raw(pawn + 0x1EB8 + 0x8, &spotted, 1)) spotted_ok = true;
        box.visible = spotted_ok ? (spotted != 0) : true;

        // Scene node -> CModelState (0x140) -> bone array pointer (+0x80), stride 0x20.
        std::uintptr_t scene = 0;
        std::uintptr_t bone_array = 0;
        if (offsets::m_pGameSceneNode != 0 &&
            mem.read(pawn + offsets::m_pGameSceneNode, scene) && valid_pointer(scene) &&
            mem.read(scene + 0x140 + 0x80, bone_array) && valid_pointer(bone_array)) {
            for (int b = 0; b < 24; ++b) {
                float bone[3] = {};
                if (!mem.read_raw(bone_array + static_cast<std::uintptr_t>(b) * 0x20, bone,
                                  sizeof(bone))) {
                    continue;
                }
                if (!std::isfinite(bone[0]) || !std::isfinite(bone[1]) ||
                    !std::isfinite(bone[2])) {
                    continue;
                }
                float bx = 0.0f, by = 0.0f;
                if (world_to_screen(view_matrix, Vec3{bone[0], bone[1], bone[2]}, in.screen_w,
                                    in.screen_h, bx, by)) {
                    box.bones[static_cast<std::size_t>(b)] = render::BonePoint{bx, by};
                    box.bone_valid[static_cast<std::size_t>(b)] = true;
                }
            }
        }

        // View direction from eye angles + view offset.
        float angles[3] = {};
        if (mem.read_raw(pawn + 0x3630, angles, sizeof(angles)) && std::isfinite(angles[0]) &&
            std::isfinite(angles[1])) {
            float view_off[3] = {0.0f, 0.0f, 64.0f};
            if (!mem.read_raw(pawn + 0xF60, view_off, sizeof(view_off)) ||
                !std::isfinite(view_off[0]) || !std::isfinite(view_off[1]) ||
                !std::isfinite(view_off[2])) {
                view_off[0] = 0.0f;
                view_off[1] = 0.0f;
                view_off[2] = 64.0f;
            }
            const float pitch = angles[0] * (3.14159265358979323846f / 180.0f);
            const float yaw = angles[1] * (3.14159265358979323846f / 180.0f);
            const float cp = std::cos(pitch);
            const Vec3 eye{origin.x + view_off[0], origin.y + view_off[1],
                           origin.z + view_off[2]};
            const float view_len = static_cast<float>(std::max(10, cfg::view_length.load()));
            const Vec3 end{eye.x + cp * std::cos(yaw) * view_len,
                           eye.y + cp * std::sin(yaw) * view_len,
                           eye.z - std::sin(pitch) * view_len};
            float ex1 = 0.0f, ey1 = 0.0f, ex2 = 0.0f, ey2 = 0.0f;
            if (world_to_screen(view_matrix, eye, in.screen_w, in.screen_h, ex1, ey1) &&
                world_to_screen(view_matrix, end, in.screen_w, in.screen_h, ex2, ey2)) {
                box.has_view = true;
                box.view_x1 = ex1;
                box.view_y1 = ey1;
                box.view_x2 = ex2;
                box.view_y2 = ey2;
            }
        }

        out.push_back(box);
    }

    // Fallback: if the controller -> pawn chain found nothing (missing/renamed
    // handle offset), scan entity-list entries directly for player pawns.
    if (out.empty()) {
        static constexpr std::uintptr_t kFallbackStrides[] = {8, 0x78, 0x70, 0x80};
        std::uintptr_t seen_pawns[64] = {};
        int seen_count = 0;
        for (std::uintptr_t stride : kFallbackStrides) {
            for (int index = 1; index <= 64; ++index) {
                std::uintptr_t pawn = 0;
                if (!read_entity_stride(mem, list, index, stride, pawn)) continue;
                if (pawn == in.local_pawn) continue;
                bool duplicate = false;
                for (int i = 0; i < seen_count; ++i) {
                    if (seen_pawns[i] == pawn) duplicate = true;
                }
                if (duplicate) continue;
                int health = 0;
                if (!mem.read(pawn + offsets::m_iHealth, health) || health <= 0 || health > 1000) {
                    continue;
                }
                std::uint8_t team_byte = 0;
                if (!mem.read(pawn + offsets::m_iTeamNum, team_byte) || team_byte > 4) continue;
                std::uint8_t life = 0;
                if (offsets::m_lifeState != 0 &&
                    mem.read(pawn + offsets::m_lifeState, life) && life != 0) {
                    continue;
                }
                Vec3 origin{};
                if (!read_origin(mem, pawn, origin)) continue;
                float feet_x = 0.0f, feet_y = 0.0f, head_x = 0.0f, head_y = 0.0f;
                Vec3 head = origin;
                head.z += 72.0f;
                if (!world_to_screen(view_matrix, origin, in.screen_w, in.screen_h, feet_x,
                                     feet_y) ||
                    !world_to_screen(view_matrix, head, in.screen_w, in.screen_h, head_x,
                                     head_y)) {
                    continue;
                }
                const float top = std::min(feet_y, head_y);
                const float bottom = std::max(feet_y, head_y);
                const float height = bottom - top;
                if (height < 4.0f || height > static_cast<float>(in.screen_h) * 2.0f) continue;
                const float width = std::max(6.0f, height * 0.45f);
                const float cx = (feet_x + head_x) * 0.5f;
                if (cx + width * 0.5f < 0.0f || cx - width * 0.5f > in.screen_w ||
                    bottom < 0.0f || top > in.screen_h) {
                    continue;
                }
                render::EspBox box;
                box.x = cx - width * 0.5f;
                box.y = top;
                box.w = width;
                box.h = height;
                {
                    float bmin_x = 0, bmin_y = 0, bmax_x = 0, bmax_y = 0;
                    std::array<render::BonePoint, 8> corners{};
                    Vec3 local_mins{-36.0f, -36.0f, 0.0f};
                    Vec3 local_maxs{36.0f, 36.0f, 72.0f};
                    read_collision_bounds(mem, pawn, local_mins, local_maxs);
                    if (project_player_obb(view_matrix, origin, local_mins, local_maxs,
                                           in.screen_w, in.screen_h, bmin_x, bmin_y, bmax_x,
                                           bmax_y, corners)) {
                        box.corners = corners;
                        box.corners_valid = true;
                    }
                }
                box.health = std::clamp(health, 0, 100);
                box.team = static_cast<int>(team_byte);
                const bool teammate = box.team != 0 && in.local_team != 0 &&
                                      box.team == in.local_team;
                box.teammate = teammate;
                if (have_local_origin) {
                    const float dx = origin.x - local_origin.x;
                    const float dy = origin.y - local_origin.y;
                    const float dz = origin.z - local_origin.z;
                    box.distance_m = std::sqrt(dx * dx + dy * dy + dz * dz) * 0.0254f;
                }
                int armor = 0;
                if (mem.read(pawn + 0x1F00, armor)) box.armor = std::clamp(armor, 0, 100);
                std::uintptr_t scene = 0;
                std::uintptr_t bone_array = 0;
                if (offsets::m_pGameSceneNode != 0 &&
                    mem.read(pawn + offsets::m_pGameSceneNode, scene) &&
                    valid_pointer(scene) &&
                    mem.read(scene + 0x140 + 0x80, bone_array) && valid_pointer(bone_array)) {
                    for (int b = 0; b < 24; ++b) {
                        float bone[3] = {};
                        if (!mem.read_raw(bone_array + static_cast<std::uintptr_t>(b) * 0x20,
                                          bone, sizeof(bone))) {
                            continue;
                        }
                        if (!std::isfinite(bone[0]) || !std::isfinite(bone[1]) ||
                            !std::isfinite(bone[2])) {
                            continue;
                        }
                        float bx = 0.0f, by = 0.0f;
                        if (world_to_screen(view_matrix, Vec3{bone[0], bone[1], bone[2]},
                                            in.screen_w, in.screen_h, bx, by)) {
                            box.bones[static_cast<std::size_t>(b)] = render::BonePoint{bx, by};
                            box.bone_valid[static_cast<std::size_t>(b)] = true;
                        }
                    }
                }
                out.push_back(box);
                if (seen_count < 64) seen_pawns[seen_count++] = pawn;
            }
            if (!out.empty()) break;
        }
    }
}

} // namespace features
