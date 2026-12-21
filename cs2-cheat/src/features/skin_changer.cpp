#include "features/skin_changer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>

#include "config.h"
#include "features/skins_catalog.h"
#include "offsets/offsets.h"

namespace features {

namespace {

// Schema offsets from a2x/cs2-dumper client_dll.hpp (2026-11-24 snapshot)
// and the FemboyChanger Core/Offsets.cs layout verified against client.dll.
namespace so {
constexpr std::uintptr_t kEntityIdentitySize = 0x70;
constexpr std::uintptr_t kEntityListChunks = 0x10;
constexpr std::uintptr_t kIdentityInstance = 0x00;
constexpr std::uintptr_t kIdentityHandle = 0x10;

constexpr std::uintptr_t kDwEntityList = 0x27145B0;

constexpr std::uintptr_t kM_pWeaponServices = 0x12F0;      // C_BasePlayerPawn
constexpr std::uintptr_t kM_hMyWeapons = 0x48;             // CPlayer_WeaponServices
constexpr std::uintptr_t kM_EconGloves = 0x17A0;           // C_CSPlayerPawn
constexpr std::uintptr_t kM_bNeedToReApplyGloves = 0x179D; // C_CSPlayerPawn

constexpr std::uintptr_t kM_AttributeManager = 0x1290; // C_EconEntity
constexpr std::uintptr_t kM_Item = 0x50;               // C_AttributeContainer
constexpr std::uintptr_t kM_AttributeList = 0x208;     // C_EconItemView
constexpr std::uintptr_t kM_Attributes = 0x8;          // CAttributeList

constexpr std::uintptr_t kM_iItemDefinitionIndex = 0x1BA; // C_EconItemView (u16)
constexpr std::uintptr_t kM_iEntityQuality = 0x1BC;       // int32
constexpr std::uintptr_t kM_iItemIDHigh = 0x1D0;          // int32
constexpr std::uintptr_t kM_iItemIDLow = 0x1D4;           // int32
constexpr std::uintptr_t kM_iAccountID = 0x1D8;           // int32
constexpr std::uintptr_t kM_bInitialized = 0x1E8;         // bool

constexpr std::uintptr_t kM_nFallbackPaintKit = 0x18A8; // int32
constexpr std::uintptr_t kM_nFallbackSeed = 0x18AC;     // int32
constexpr std::uintptr_t kM_flFallbackWear = 0x18B0;    // float
constexpr std::uintptr_t kM_nFallbackStatTrak = 0x18B4; // int32

constexpr std::uintptr_t kAttrSize = 72; // CEconItemAttribute
constexpr std::uintptr_t kAttrDefIndex = 0x30;
constexpr std::uintptr_t kAttrValue = 0x34;
constexpr std::uintptr_t kAttrInitialValue = 0x38;
constexpr std::uint16_t kAttrPaintKit = 6;
constexpr std::uint16_t kAttrSeed = 7;
constexpr std::uint16_t kAttrWear = 8;

constexpr int kKnifeCt = 42;
constexpr int kKnifeT = 59;
constexpr int kKnifeDefMin = 500;
constexpr int kKnifeDefMax = 599;
} // namespace so

bool valid_ptr(std::uintptr_t ptr) {
    return ptr >= 0x10000 && ptr < 0x00007FFFFFFFFFFFULL;
}

bool is_knife(int def_index) {
    return def_index == so::kKnifeCt || def_index == so::kKnifeT ||
           (def_index >= so::kKnifeDefMin && def_index <= so::kKnifeDefMax);
}

// Resolves a CHandle through the chunked entity system (FemboyChanger layout:
// 512 identities per chunk, identity stride 0x70), then falls back to the flat
// pointer-array strides used by ESP (8 / 0x78 / 0x70 / 0x80).
std::uintptr_t entity_from_handle(const memory::Memory& mem, std::uintptr_t entity_system,
                                  int handle) {
    if (handle == 0 || handle == -1 || !valid_ptr(entity_system)) return 0;
    const int index = handle & 0x7FFF;
    std::uintptr_t chunk = 0;
    if (!mem.read(entity_system + so::kEntityListChunks + 8u * static_cast<std::uintptr_t>(index >> 9),
                  chunk) ||
        !valid_ptr(chunk)) {
        return 0;
    }

    // FemboyChanger identity layout with handle validation.
    const std::uintptr_t identity =
        chunk + so::kEntityIdentitySize * static_cast<std::uintptr_t>(index & 0x1FF);
    int stored_handle = 0;
    std::uintptr_t instance = 0;
    if (mem.read(identity + so::kIdentityHandle, stored_handle) && stored_handle == handle &&
        mem.read(identity + so::kIdentityInstance, instance) && valid_ptr(instance)) {
        return instance;
    }

    // Flat entity-list fallback (same stride candidates as features/esp.cpp).
    static constexpr std::uintptr_t kStrides[] = {8, 0x78, 0x70, 0x80};
    for (std::uintptr_t stride : kStrides) {
        std::uintptr_t entity = 0;
        const std::uintptr_t slot = chunk + stride * static_cast<std::uintptr_t>(index & 0x1FF);
        if (mem.read(slot, entity) && valid_ptr(entity)) return entity;
    }
    return 0;
}

// Updates paint-kit / seed / wear attributes already present on an item view
// (AttributeManager.UpdateInPlace). Lists owned by the game are edited in place;
// empty lists are left alone (no allocation outside the injected process).
void update_attributes(const memory::Memory& mem, std::uintptr_t item_view, int paint_kit,
                       int seed, float wear) {
    const std::uintptr_t list_addr = item_view + so::kM_AttributeList + so::kM_Attributes;
    int size = 0;
    std::uintptr_t elements = 0;
    if (!mem.read(list_addr, size) || size <= 0 || size > 64) return;
    if (!mem.read(list_addr + 8, elements) || !valid_ptr(elements)) return;
    for (int i = 0; i < size; ++i) {
        const std::uintptr_t entry = elements + static_cast<std::uintptr_t>(i) * so::kAttrSize;
        std::uint16_t def_index = 0;
        if (!mem.read(entry + so::kAttrDefIndex, def_index)) return;
        float value = 0.0f;
        bool write = false;
        if (def_index == so::kAttrPaintKit) {
            value = static_cast<float>(paint_kit);
            write = true;
        } else if (def_index == so::kAttrSeed) {
            value = static_cast<float>(seed);
            write = true;
        } else if (def_index == so::kAttrWear) {
            value = wear;
            write = true;
        }
        if (write) {
            mem.write(entry + so::kAttrValue, value);
            mem.write(entry + so::kAttrInitialValue, value);
        }
    }
}

struct Selection {
    const skins::SkinWeaponInfo* weapon = nullptr;
    int weapon_index = 0;
    int skin_index = 0;
    int paint_kit = 0;
    int seed = 0;
    int stat_trak = -1;
    float wear = 0.001f;
    const char* skin_name = "";
};

Selection current_selection() {
    Selection s;
    s.weapon_index = std::clamp(cfg::skin_weapon_index.load(), 0, skins::kSkinWeaponCount - 1);
    s.weapon = &skins::skin_weapon(s.weapon_index);
    s.skin_index = std::clamp(cfg::skin_index.load(), 0, std::max(0, s.weapon->skin_count - 1));
    s.paint_kit = s.weapon->paint_kits[s.skin_index];
    s.skin_name = s.weapon->skin_names[s.skin_index];
    s.seed = std::clamp(cfg::skin_pattern_seed.load(), 0, 1000);
    const int wear_pct = std::clamp(cfg::skin_wear_pct.load(), 0, 100);
    s.wear = wear_pct == 0 ? 0.001f : static_cast<float>(wear_pct) / 100.0f;
    s.stat_trak = cfg::skin_stattrak_enabled.load()
                      ? std::clamp(cfg::skin_stattrak_count.load(), 0, 9999)
                      : -1;
    return s;
}

bool apply_to_weapon(const memory::Memory& mem, std::uintptr_t weapon, const Selection& sel) {
    const std::uintptr_t item_view = weapon + so::kM_AttributeManager + so::kM_Item;
    std::uint16_t def_index = 0;
    if (!mem.read(item_view + so::kM_iItemDefinitionIndex, def_index)) return false;

    const bool knife_selected = sel.weapon->kind == 1;
    if (knife_selected) {
        if (!is_knife(def_index)) return false;
        if (static_cast<int>(def_index) != sel.weapon->def_index) {
            // Knife type swap (FemboyChanger reasserts this every tick because the
            // server can put the stock knife definition back).
            mem.write(item_view + so::kM_iItemDefinitionIndex,
                      static_cast<std::uint16_t>(sel.weapon->def_index));
            mem.write(item_view + so::kM_iEntityQuality, 3);
            mem.write(item_view + so::kM_iAccountID, static_cast<int>(0x1337BEEF));
        }
    } else {
        if (static_cast<int>(def_index) != sel.weapon->def_index) return false;
    }

    mem.write(item_view + so::kM_iItemIDHigh, -1);
    mem.write(weapon + so::kM_nFallbackPaintKit, sel.paint_kit);
    mem.write(weapon + so::kM_nFallbackSeed, sel.seed);
    mem.write(weapon + so::kM_flFallbackWear, sel.wear);
    mem.write(weapon + so::kM_nFallbackStatTrak, sel.stat_trak);
    update_attributes(mem, item_view, sel.paint_kit, sel.seed, sel.wear);
    return true;
}

bool apply_gloves(const memory::Memory& mem, std::uintptr_t local_pawn, const Selection& sel) {
    const std::uintptr_t item_view = local_pawn + so::kM_EconGloves;
    mem.write<std::uint8_t>(item_view + so::kM_bInitialized, 0);
    mem.write(item_view + so::kM_iItemDefinitionIndex,
              static_cast<std::uint16_t>(sel.weapon->def_index));
    mem.write(item_view + so::kM_iItemIDHigh, -1);
    mem.write(item_view + so::kM_iItemIDLow, -1);
    mem.write(item_view + so::kM_iEntityQuality, 3);
    mem.write(item_view + so::kM_iAccountID, static_cast<int>(0x1337BEEF));
    update_attributes(mem, item_view, sel.paint_kit, sel.seed, sel.wear);
    mem.write<std::uint8_t>(item_view + so::kM_bInitialized, 1);
    mem.write<std::uint8_t>(local_pawn + so::kM_bNeedToReApplyGloves, 1);
    return true;
}

} // namespace

SkinApplyResult run_skin_changer(const memory::Memory& mem, std::uintptr_t client_base,
                                 std::uintptr_t local_pawn) {
    SkinApplyResult result;
    if (!cfg::skin_changer.load() || !mem.is_attached() || client_base == 0 || local_pawn == 0) {
        return result;
    }

    // Throttle writes; re-applying every ~120 ms keeps knife definitions pinned
    // without hammering memory every frame.
    static auto last_run = std::chrono::steady_clock::now() - std::chrono::milliseconds(500);
    const auto now = std::chrono::steady_clock::now();
    if (now - last_run < std::chrono::milliseconds(120)) return result;
    last_run = now;

    const Selection sel = current_selection();
    result.skin = sel.skin_name ? sel.skin_name : "";
    result.weapon_name = sel.weapon->name ? sel.weapon->name : "";

    if (sel.weapon->kind == 2) {
        result.applied = apply_gloves(mem, local_pawn, sel);
        return result;
    }

    const std::uintptr_t list_off =
        offsets::dwEntityList != 0 ? offsets::dwEntityList : so::kDwEntityList;
    std::uintptr_t entity_system = 0;
    if (!mem.read(client_base + list_off, entity_system) || !valid_ptr(entity_system)) {
        return result;
    }

    std::uintptr_t weapon_services = 0;
    if (!mem.read(local_pawn + so::kM_pWeaponServices, weapon_services) ||
        !valid_ptr(weapon_services)) {
        return result;
    }
    int weapon_count = 0;
    std::uintptr_t weapon_array = 0;
    if (!mem.read(weapon_services + so::kM_hMyWeapons, weapon_count) || weapon_count <= 0 ||
        weapon_count > 64) {
        return result;
    }
    if (!mem.read(weapon_services + so::kM_hMyWeapons + 8, weapon_array) ||
        !valid_ptr(weapon_array)) {
        return result;
    }

    for (int i = 0; i < weapon_count; ++i) {
        int handle = 0;
        if (!mem.read(weapon_array + static_cast<std::uintptr_t>(i) * 4, handle)) continue;
        const std::uintptr_t weapon = entity_from_handle(mem, entity_system, handle);
        if (weapon == 0) continue;
        if (apply_to_weapon(mem, weapon, sel)) {
            result.applied = true;
            result.weapon = weapon;
            break;
        }
    }
    return result;
}

} // namespace features
