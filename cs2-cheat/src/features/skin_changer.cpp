#include "features/skin_changer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "config.h"
#include "features/skins_catalog.h"
#include "offsets/offsets.h"

namespace features {

namespace {

// ---------------------------------------------------------------------------
// Offsets / patterns ported from FemboyChanger (Core/Offsets.cs, SkinChanger.cs,
// AttributeManager.cs, ModelSwap.cs, ConVars.cs) and a2x/cs2-dumper
// client_dll.hpp (2026-11-24) + offsets.hpp (2026-12-08).
// ---------------------------------------------------------------------------
namespace so {
constexpr std::uintptr_t kEntityIdentitySize = 0x70;
constexpr std::uintptr_t kEntityListChunks = 0x10;
constexpr std::uintptr_t kIdentityInstance = 0x00;
constexpr std::uintptr_t kIdentityHandle = 0x10;
constexpr std::uintptr_t kDwEntityListFallback = 0x27145B0;

constexpr std::uintptr_t kM_pWeaponServices = 0x12F0;      // C_BasePlayerPawn
constexpr std::uintptr_t kM_hMyWeapons = 0x48;             // CPlayer_WeaponServices
constexpr std::uintptr_t kM_EconGloves = 0x17A0;           // C_CSPlayerPawn
constexpr std::uintptr_t kM_bNeedToReApplyGloves = 0x179D; // C_CSPlayerPawn

constexpr std::uintptr_t kM_AttributeManager = 0x1290; // C_EconEntity
constexpr std::uintptr_t kM_Item = 0x50;               // C_AttributeContainer
constexpr std::uintptr_t kM_AttributeList = 0x208;     // C_EconItemView
constexpr std::uintptr_t kM_Attributes = 0x8;          // CAttributeList

constexpr std::uintptr_t kM_iItemDefinitionIndex = 0x1BA;
constexpr std::uintptr_t kM_iEntityQuality = 0x1BC;
constexpr std::uintptr_t kM_iItemIDHigh = 0x1D0;
constexpr std::uintptr_t kM_iItemIDLow = 0x1D4;
constexpr std::uintptr_t kM_iAccountID = 0x1D8;
constexpr std::uintptr_t kM_bInitialized = 0x1E8;

constexpr std::uintptr_t kM_nFallbackPaintKit = 0x18A8;
constexpr std::uintptr_t kM_nFallbackSeed = 0x18AC;
constexpr std::uintptr_t kM_flFallbackWear = 0x18B0;
constexpr std::uintptr_t kM_nFallbackStatTrak = 0x18B4;

constexpr std::uintptr_t kAttrSize = 72; // sizeof(CEconItemAttribute)
constexpr std::uintptr_t kAttrDefIndex = 0x30;
constexpr std::uintptr_t kAttrValue = 0x34;
constexpr std::uintptr_t kAttrInitialValue = 0x38;
constexpr std::uint16_t kAttrPaintKit = 6;
constexpr std::uint16_t kAttrSeed = 7;
constexpr std::uint16_t kAttrWear = 8;
constexpr std::uintptr_t kListAllocationCountOffset = 0x14;
constexpr std::uint32_t kExternalConstBufferMarker = 0xC0000000u;

constexpr std::uintptr_t kEntityAttributeCountOffset =
    kM_AttributeManager + kM_Item + kM_AttributeList + kM_Attributes; // 0x14F0

constexpr int kKnifeCt = 42;
constexpr int kKnifeT = 59;
constexpr int kKnifeDefMin = 500;
constexpr int kKnifeDefMax = 599;

// FemboyChanger signatures (client.dll).
constexpr const char* kRegenerateSig =
    "48 83 EC ? E8 ? ? ? ? 48 85 C0 0F 84 ? ? ? ? 48 8B 10";
constexpr std::uintptr_t kRegeneratePatchOffset = 0x52;
constexpr std::uint16_t kRegenerateOriginalWord = 0x0AA8;

constexpr const char* kSetModelSig =
    "40 53 48 83 EC 20 48 8B D9 4C 8B C2 48 8B 0D ? ? ? ? 48 8D 54 24 40 48 8B 01 "
    "FF 50 60 48 8B 54 24 40 48 8B CB E8 ? ? ? ? 48 83 C4 20 5B C3";
constexpr int kGetStaticDataVIndex = 16; // C_EconItemView
constexpr int kGetModelPathVIndex = 7;   // item definition

constexpr const char* kConVarRegistrationPattern =
    "48 8D 15 ? ? ? ? 48 8D 0D ? ? ? ? E8";
constexpr int kConVarRefDataOffset = 8;
constexpr int kConVarDataValueOffset = 88;
constexpr const char* kWeaponSkinForceLegacy = "weapon_skin_force_legacy";
constexpr int kForceLegacyPerPaintKit = 2;
} // namespace so

bool valid_ptr(std::uintptr_t ptr) {
    return ptr >= 0x10000 && ptr < 0x00007FFFFFFFF000ULL;
}

bool is_knife(int def_index) {
    return def_index == so::kKnifeCt || def_index == so::kKnifeT ||
           (def_index >= so::kKnifeDefMin && def_index <= so::kKnifeDefMax);
}

// ---------------------------------------------------------------------------
// Signature scanning helpers (FemboyChanger Core/Memory.cs SigScan/ScanAll/
// ResolveRip/FindAsciiString), reading client.dll in 1 MiB chunks.
// ---------------------------------------------------------------------------
struct Pattern {
    std::vector<std::uint8_t> bytes;
    std::vector<std::uint8_t> mask;
    explicit Pattern(const char* text) {
        const char* p = text;
        while (*p) {
            while (*p == ' ') ++p;
            if (!*p) break;
            if (p[0] == '?') {
                bytes.push_back(0);
                mask.push_back(0);
                ++p;
                if (*p == '?') ++p;
            } else {
                auto hex = [](char c) -> int {
                    if (c >= '0' && c <= '9') return c - '0';
                    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                    return -1;
                };
                const int hi = hex(p[0]);
                const int lo = p[1] ? hex(p[1]) : -1;
                if (hi < 0 || lo < 0) break;
                bytes.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
                mask.push_back(1);
                p += 2;
            }
        }
    }
    bool valid() const { return !bytes.empty(); }
};

std::vector<std::uintptr_t> scan_all(const memory::Memory& mem, std::uintptr_t base,
                                     std::size_t size, const Pattern& pat, std::size_t limit) {
    std::vector<std::uintptr_t> hits;
    if (!mem.is_attached() || base == 0 || size == 0 || !pat.valid()) return hits;
    const std::size_t plen = pat.bytes.size();
    const std::size_t chunk = 1u << 20;
    std::vector<std::uint8_t> buf(chunk + plen);
    std::size_t pos = 0;
    while (pos < size && hits.size() < limit) {
        const std::size_t want = std::min(chunk + plen - 1, size - pos);
        if (!mem.read_raw(base + pos, buf.data(), want)) {
            pos += chunk;
            continue;
        }
        const std::size_t last = want >= plen ? want - plen : 0;
        for (std::size_t i = 0; i <= last && hits.size() < limit; ++i) {
            bool match = true;
            for (std::size_t j = 0; j < plen; ++j) {
                if (pat.mask[j] && buf[i + j] != pat.bytes[j]) {
                    match = false;
                    break;
                }
            }
            if (match) hits.push_back(base + pos + i);
        }
        pos += chunk;
    }
    return hits;
}

std::uintptr_t sig_scan(const memory::Memory& mem, std::uintptr_t base, std::size_t size,
                        const char* pattern) {
    Pattern pat(pattern);
    const auto hits = scan_all(mem, base, size, pat, 1);
    return hits.empty() ? 0 : hits[0];
}

std::uintptr_t find_ascii_string(const memory::Memory& mem, std::uintptr_t base, std::size_t size,
                                 const char* text) {
    std::string pat;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p; ++p) {
        char hex[4];
        std::snprintf(hex, sizeof(hex), "%02X ", *p);
        pat += hex;
    }
    pat += "00";
    return sig_scan(mem, base, size, pat.c_str());
}

std::uintptr_t resolve_rip(const memory::Memory& mem, std::uintptr_t address, int disp_offset,
                           int length) {
    std::int32_t disp = 0;
    if (!mem.read(address + static_cast<std::uintptr_t>(disp_offset), disp)) return 0;
    return static_cast<std::uintptr_t>(static_cast<std::intptr_t>(address) + length + disp);
}

// ---------------------------------------------------------------------------
// State (reset when the target pid changes or when the user disables the module)
// ---------------------------------------------------------------------------
std::uint32_t g_pid = 0;
std::uintptr_t g_client_base = 0;
std::size_t g_client_size = 0;
std::uintptr_t g_regenerate_addr = 0;
bool g_regenerate_patched = false;
bool g_regenerate_patch_failed = false;
std::uintptr_t g_set_model_addr = 0;
bool g_set_model_scanned = false;
std::uintptr_t g_attr_vtable = 0;
std::vector<std::uintptr_t> g_owned_attr_blocks;
std::uintptr_t g_legacy_convar_addr = 0;
int g_legacy_convar_original = 0;
bool g_legacy_convar_overridden = false;
bool g_legacy_convar_scanned = false;
std::uintptr_t g_last_pawn = 0;

void reset_state(const memory::Memory& mem) {
    if (g_regenerate_patched && g_regenerate_addr != 0) {
        const std::uint16_t original = so::kRegenerateOriginalWord;
        mem.write_protected(g_regenerate_addr + so::kRegeneratePatchOffset, &original,
                            sizeof(original));
    }
    if (g_legacy_convar_overridden && g_legacy_convar_addr != 0) {
        mem.write(g_legacy_convar_addr, g_legacy_convar_original);
    }
    g_regenerate_addr = 0;
    g_regenerate_patched = false;
    g_regenerate_patch_failed = false;
    g_set_model_addr = 0;
    g_set_model_scanned = false;
    g_attr_vtable = 0;
    g_owned_attr_blocks.clear();
    g_legacy_convar_addr = 0;
    g_legacy_convar_original = 0;
    g_legacy_convar_overridden = false;
    g_legacy_convar_scanned = false;
}

bool ensure_client_bounds(const memory::Memory& mem, std::uintptr_t client_base) {
    if (g_client_base == client_base && g_client_size != 0) return true;
    std::uintptr_t base = 0;
    std::size_t size = 0;
    if (!mem.module_bounds("client.dll", base, size) || base == 0 || size == 0) {
        // Native Linux CS2 maps libclient.so; accept the runtime base if bounds fail.
        base = client_base;
        size = 0x4000000;
    }
    g_client_base = base;
    g_client_size = size;
    return g_client_size != 0;
}

// ---------------------------------------------------------------------------
// AttributeManager (FemboyChanger Core/AttributeManager.cs)
// ---------------------------------------------------------------------------
std::uintptr_t attr_list_address(std::uintptr_t item_view) {
    return item_view + so::kM_AttributeList + so::kM_Attributes;
}

void observe_attribute_vtable(const memory::Memory& mem, std::uintptr_t item_view) {
    if (g_attr_vtable != 0) return;
    int size = 0;
    std::uintptr_t elements = 0;
    const std::uintptr_t list = attr_list_address(item_view);
    if (!mem.read(list, size) || size <= 0 || size > 64) return;
    if (!mem.read(list + 8, elements) || !valid_ptr(elements)) return;
    std::uintptr_t vtable = 0;
    if (mem.read(elements, vtable) && vtable != 0) g_attr_vtable = vtable;
}

bool update_attributes_in_place(const memory::Memory& mem, int size, std::uintptr_t elements,
                                int paint_kit, int seed, float wear) {
    if (size > 64) return false;
    bool wrote_paint = false;
    for (int i = 0; i < size; ++i) {
        const std::uintptr_t entry = elements + static_cast<std::uintptr_t>(i) * so::kAttrSize;
        std::uint16_t def_index = 0;
        if (!mem.read(entry + so::kAttrDefIndex, def_index)) return false;
        float value = 0.0f;
        bool write = false;
        if (def_index == so::kAttrPaintKit) {
            value = static_cast<float>(paint_kit);
            write = true;
            wrote_paint = true;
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
    return wrote_paint;
}

bool apply_attributes(const memory::Memory& mem, std::uintptr_t item_view, int paint_kit,
                      int seed, float wear) {
    if (paint_kit <= 0) return false;
    const std::uintptr_t list = attr_list_address(item_view);
    int size = 0;
    std::uintptr_t elements = 0;
    if (!mem.read(list, size)) return false;
    if (!mem.read(list + 8, elements)) return false;
    if (size > 0 && elements != 0) {
        return update_attributes_in_place(mem, size, elements, paint_kit, seed, wear);
    }
    if (size != 0 || elements != 0) return false;

    // Create a 3-attribute list (paint kit / seed / wear), exactly like
    // AttributeManager.Create: publish the pointer, mark the buffer as
    // external-const so the game never frees it, then publish the size.
    std::uint8_t block[so::kAttrSize * 3];
    std::memset(block, 0, sizeof(block));
    auto put_attr = [&](int index, std::uint16_t def, float value) {
        std::uint8_t* a = block + static_cast<std::size_t>(index) * so::kAttrSize;
        std::memcpy(a, &g_attr_vtable, sizeof(g_attr_vtable));
        std::memcpy(a + so::kAttrDefIndex, &def, sizeof(def));
        std::memcpy(a + so::kAttrValue, &value, sizeof(value));
        std::memcpy(a + so::kAttrInitialValue, &value, sizeof(value));
    };
    put_attr(0, so::kAttrPaintKit, static_cast<float>(paint_kit));
    put_attr(1, so::kAttrSeed, static_cast<float>(seed));
    put_attr(2, so::kAttrWear, wear);

    const std::uintptr_t remote_block = mem.allocate(sizeof(block), false);
    if (remote_block == 0) return false;
    if (!mem.write_raw(remote_block, block, sizeof(block))) {
        mem.free_memory(remote_block);
        return false;
    }
    const std::uint32_t marker = so::kExternalConstBufferMarker;
    if (!mem.write(list + 8, remote_block) || !mem.write(list + so::kListAllocationCountOffset, marker) ||
        !mem.write(list, static_cast<int>(3))) {
        mem.free_memory(remote_block);
        return false;
    }
    g_owned_attr_blocks.push_back(remote_block);
    return true;
}

// ---------------------------------------------------------------------------
// RegenerateWeaponSkins patch + call (FemboyChanger SkinChanger.cs)
// ---------------------------------------------------------------------------
bool ensure_regenerate_patch(const memory::Memory& mem) {
    if (g_regenerate_patched) return true;
    if (g_regenerate_patch_failed) return false;
    if (g_regenerate_addr == 0) {
        if (g_client_size == 0) return false;
        g_regenerate_addr =
            sig_scan(mem, g_client_base, g_client_size, so::kRegenerateSig);
        if (g_regenerate_addr == 0) {
            g_regenerate_patch_failed = true;
            return false;
        }
    }
    const std::uintptr_t patch_site = g_regenerate_addr + so::kRegeneratePatchOffset;
    std::uint16_t expected = 0;
    if (!mem.read(patch_site, expected)) {
        g_regenerate_patch_failed = true;
        return false;
    }
    const std::uint16_t target = static_cast<std::uint16_t>(so::kEntityAttributeCountOffset);
    if (expected == target) {
        g_regenerate_patched = true;
        return true;
    }
    if (expected != so::kRegenerateOriginalWord) {
        g_regenerate_patch_failed = true;
        return false;
    }
    if (!mem.write_protected(patch_site, &target, sizeof(target))) {
        g_regenerate_patch_failed = true;
        return false;
    }
    g_regenerate_patched = true;
    return true;
}

void call_regenerate(const memory::Memory& mem) {
    if (!g_regenerate_patched || g_regenerate_addr == 0) return;
    mem.call_function(g_regenerate_addr, 0);
}

// ---------------------------------------------------------------------------
// ModelSwap (FemboyChanger Core/ModelSwap.cs)
// ---------------------------------------------------------------------------
bool refresh_model(const memory::Memory& mem, std::uintptr_t weapon, std::uintptr_t item_view) {
    if (!g_set_model_scanned) {
        g_set_model_scanned = true;
        if (g_client_size != 0) {
            g_set_model_addr = sig_scan(mem, g_client_base, g_client_size, so::kSetModelSig);
        }
    }
    if (g_set_model_addr == 0) return false;

    if (mem.is_self()) {
        // In-process build (Windows DLL or Linux .so): call the virtuals and
        // CBaseModelEntity::SetModel directly, same chain as ModelSwap.BuildStub.
        using GetStaticDataFn = void* (*)(void*);
        using GetModelPathFn = const char* (*)(void*);
        using SetModelFn = void (*)(void*, const char*);
        auto** vtable = *reinterpret_cast<void***>(item_view);
        if (!vtable || !vtable[so::kGetStaticDataVIndex]) return false;
        void* item_def =
            reinterpret_cast<GetStaticDataFn>(vtable[so::kGetStaticDataVIndex])(
                reinterpret_cast<void*>(item_view));
        if (!valid_ptr(reinterpret_cast<std::uintptr_t>(item_def))) return false;
        auto** def_vtable = *reinterpret_cast<void***>(item_def);
        if (!def_vtable || !def_vtable[so::kGetModelPathVIndex]) return false;
        const char* model_path =
            reinterpret_cast<GetModelPathFn>(def_vtable[so::kGetModelPathVIndex])(item_def);
        if (!valid_ptr(reinterpret_cast<std::uintptr_t>(model_path))) return false;
        reinterpret_cast<SetModelFn>(g_set_model_addr)(reinterpret_cast<void*>(weapon),
                                                       model_path);
        return true;
    }

#if defined(_WIN32)
    // External Windows helper: remote shellcode stub identical to ModelSwap.cs.
    std::vector<std::uint8_t> code;
    auto emit = [&](std::initializer_list<std::uint8_t> bytes) {
        code.insert(code.end(), bytes.begin(), bytes.end());
    };
    auto emit64 = [&](std::uint64_t value) {
        for (int i = 0; i < 8; ++i) code.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
    };
    auto mov_rcx = [&](std::uint64_t value) {
        emit({0x48, 0xB9});
        emit64(value);
    };
    emit({0x48, 0x83, 0xEC, 0x28});
    mov_rcx(item_view);
    emit({0x48, 0x8B, 0x01});
    emit({0xFF, 0x90});
    emit64(static_cast<std::uint64_t>(so::kGetStaticDataVIndex * 8));
    emit({0x48, 0x85, 0xC0});
    emit({0x74, 0x27});
    emit({0x48, 0x8B, 0xC8});
    emit({0x48, 0x8B, 0x01});
    emit({0xFF, 0x50, static_cast<std::uint8_t>(so::kGetModelPathVIndex * 8)});
    emit({0x48, 0x85, 0xC0});
    emit({0x74, 0x19});
    emit({0x48, 0x8B, 0xD0});
    mov_rcx(weapon);
    emit({0x48, 0xB8});
    emit64(g_set_model_addr);
    emit({0xFF, 0xD0});
    emit({0x48, 0x83, 0xC4, 0x28});
    emit({0xC3});
    return mem.call_stub(code.data(), code.size());
#else
    return false;
#endif
}

// ---------------------------------------------------------------------------
// Legacy model convar (FemboyChanger Core/ConVars.cs)
// ---------------------------------------------------------------------------
void ensure_legacy_convar(const memory::Memory& mem, bool need_legacy) {
    if (g_legacy_convar_scanned == false) {
        g_legacy_convar_scanned = true;
        if (g_client_size == 0) return;
        const std::uintptr_t name = find_ascii_string(mem, g_client_base, g_client_size,
                                                      so::kWeaponSkinForceLegacy);
        if (name == 0) return;
        Pattern reg(so::kConVarRegistrationPattern);
        const auto sites = scan_all(mem, g_client_base, g_client_size, reg, 20000);
        for (std::uintptr_t site : sites) {
            if (resolve_rip(mem, site, 3, 7) != name) continue;
            const std::uintptr_t convar_ref = resolve_rip(mem, site + 7, 3, 7);
            if (convar_ref == 0) continue;
            std::uintptr_t data = 0;
            if (!mem.read(convar_ref + so::kConVarRefDataOffset, data) || data == 0) continue;
            g_legacy_convar_addr = data + so::kConVarDataValueOffset;
            mem.read(g_legacy_convar_addr, g_legacy_convar_original);
            break;
        }
    }
    if (!need_legacy || g_legacy_convar_addr == 0 || g_legacy_convar_overridden) return;
    int current = 0;
    if (!mem.read(g_legacy_convar_addr, current) || current != 0) return;
    if (mem.write(g_legacy_convar_addr, so::kForceLegacyPerPaintKit)) {
        g_legacy_convar_overridden = true;
    }
}

// ---------------------------------------------------------------------------
// Entity list + weapon / glove application
// ---------------------------------------------------------------------------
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
    const std::uintptr_t identity =
        chunk + so::kEntityIdentitySize * static_cast<std::uintptr_t>(index & 0x1FF);
    int stored_handle = 0;
    std::uintptr_t instance = 0;
    if (mem.read(identity + so::kIdentityHandle, stored_handle) && stored_handle == handle &&
        mem.read(identity + so::kIdentityInstance, instance) && valid_ptr(instance)) {
        return instance;
    }
    static constexpr std::uintptr_t kStrides[] = {8, 0x78, 0x70, 0x80};
    for (std::uintptr_t stride : kStrides) {
        std::uintptr_t entity = 0;
        const std::uintptr_t slot = chunk + stride * static_cast<std::uintptr_t>(index & 0x1FF);
        if (mem.read(slot, entity) && valid_ptr(entity)) return entity;
    }
    return 0;
}

struct Selection {
    const skins::SkinWeaponInfo* weapon = nullptr;
    int weapon_index = 0;
    int skin_index = 0;
    int paint_kit = 0;
    int seed = 0;
    int stat_trak = -1;
    float wear = 0.001f;
    bool legacy = false;
    const char* skin_name = "";
};

Selection current_selection() {
    Selection s;
    s.weapon_index = std::clamp(cfg::skin_weapon_index.load(), 0, skins::kSkinWeaponCount - 1);
    s.weapon = &skins::skin_weapon(s.weapon_index);
    s.skin_index = std::clamp(cfg::skin_index.load(), 0, std::max(0, s.weapon->skin_count - 1));
    s.paint_kit = s.weapon->paint_kits[s.skin_index];
    s.skin_name = s.weapon->skin_names[s.skin_index];
    s.legacy = s.weapon->legacy[s.skin_index] != 0;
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
    bool def_changed = false;
    if (knife_selected) {
        if (!is_knife(def_index)) return false;
        if (static_cast<int>(def_index) != sel.weapon->def_index) {
            if (!mem.write(item_view + so::kM_iItemDefinitionIndex,
                           static_cast<std::uint16_t>(sel.weapon->def_index))) {
                return false;
            }
            mem.write(item_view + so::kM_iEntityQuality, 3);
            mem.write(item_view + so::kM_iAccountID, static_cast<int>(0x1337BEEF));
            def_changed = true;
        }
    } else {
        if (static_cast<int>(def_index) != sel.weapon->def_index) return false;
    }

    observe_attribute_vtable(mem, item_view);
    mem.write(item_view + so::kM_iItemIDHigh, -1);
    mem.write(weapon + so::kM_nFallbackPaintKit, sel.paint_kit);
    mem.write(weapon + so::kM_nFallbackSeed, sel.seed);
    mem.write(weapon + so::kM_flFallbackWear, sel.wear);
    mem.write(weapon + so::kM_nFallbackStatTrak, sel.stat_trak);
    apply_attributes(mem, item_view, sel.paint_kit, sel.seed, sel.wear);
    if (def_changed) refresh_model(mem, weapon, item_view);
    return true;
}

bool apply_gloves(const memory::Memory& mem, std::uintptr_t local_pawn, const Selection& sel) {
    const std::uintptr_t item_view = local_pawn + so::kM_EconGloves;
    observe_attribute_vtable(mem, item_view);
    mem.write<std::uint8_t>(item_view + so::kM_bInitialized, 0);
    mem.write(item_view + so::kM_iItemDefinitionIndex,
              static_cast<std::uint16_t>(sel.weapon->def_index));
    mem.write(item_view + so::kM_iItemIDHigh, -1);
    mem.write(item_view + so::kM_iItemIDLow, -1);
    mem.write(item_view + so::kM_iEntityQuality, 3);
    mem.write(item_view + so::kM_iAccountID, static_cast<int>(0x1337BEEF));
    apply_attributes(mem, item_view, sel.paint_kit, sel.seed, sel.wear);
    mem.write<std::uint8_t>(item_view + so::kM_bInitialized, 1);
    mem.write<std::uint8_t>(local_pawn + so::kM_bNeedToReApplyGloves, 1);
    return true;
}

} // namespace

void reset_skin_changer(const memory::Memory& mem) {
    if (mem.is_attached()) reset_state(mem);
    g_pid = 0;
    g_client_base = 0;
    g_client_size = 0;
    g_last_pawn = 0;
}

SkinApplyResult run_skin_changer(const memory::Memory& mem, std::uintptr_t client_base,
                                 std::uintptr_t local_pawn) {
    SkinApplyResult result;
    if (!cfg::skin_changer.load() || !mem.is_attached() || client_base == 0 || local_pawn == 0) {
        return result;
    }
    if (g_pid != mem.pid()) {
        reset_state(mem);
        g_pid = mem.pid();
        g_client_base = 0;
        g_client_size = 0;
    }
    g_last_pawn = local_pawn;
    ensure_client_bounds(mem, client_base);

    // Throttle writes; re-asserting every ~120 ms keeps networked knife
    // definitions and glove flags pinned without hammering memory every frame.
    static auto last_run = std::chrono::steady_clock::now() - std::chrono::milliseconds(500);
    const auto now = std::chrono::steady_clock::now();
    if (now - last_run < std::chrono::milliseconds(120)) return result;
    last_run = now;

    const Selection sel = current_selection();
    result.skin = sel.skin_name ? sel.skin_name : "";
    result.weapon_name = sel.weapon->name ? sel.weapon->name : "";

    ensure_legacy_convar(mem, sel.legacy);
    const bool regenerate_ok = ensure_regenerate_patch(mem);

    if (sel.weapon->kind == 2) {
        result.applied = apply_gloves(mem, local_pawn, sel);
        if (result.applied && regenerate_ok) call_regenerate(mem);
        return result;
    }

    const std::uintptr_t list_off =
        offsets::dwEntityList != 0 ? offsets::dwEntityList : so::kDwEntityListFallback;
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
            if (regenerate_ok) call_regenerate(mem);
            break;
        }
    }
    return result;
}

} // namespace features
