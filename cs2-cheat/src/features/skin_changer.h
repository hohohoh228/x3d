#pragma once

#include <cstdint>
#include <string>

#include "memory/memory.h"

namespace features {

struct SkinApplyResult {
    bool applied = false;
    std::uintptr_t weapon = 0;
    std::string skin;
    std::string weapon_name;
};

// Applies the selected skin from cfg::skin_* using the FemboyChanger logic:
// entity-list handle lookup -> CPlayer_WeaponServices::m_hMyWeapons ->
// C_EconItemView fallback paint kit / seed / wear / StatTrak + in-place
// attribute updates; knives reassert m_iItemDefinitionIndex, gloves use
// C_CSPlayerPawn::m_EconGloves. Throttled internally; safe to call every tick.
SkinApplyResult run_skin_changer(const memory::Memory& mem, std::uintptr_t client_base,
                                 std::uintptr_t local_pawn);

// Restores the RegenerateWeaponSkins patch / legacy convar and drops cached
// state (called when SKIN_CHANGER is disabled or the cheat stops).
void reset_skin_changer(const memory::Memory& mem);

} // namespace features
