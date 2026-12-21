#pragma once

#include <cstdint>
#include <string>

namespace offsets {

// Runtime-updatable offsets (defined in offsets.cpp). They are filled by
// updater::update_offsets() or by loading offsets.ini saved by the x3d menu.
extern std::uintptr_t dwEntityList;
extern std::uintptr_t dwGlobalVars;
extern std::uintptr_t dwLocalPlayerController;
extern std::uintptr_t dwLocalPlayerPawn;
extern std::uintptr_t dwViewMatrix;
extern std::uintptr_t dwViewAngles;
extern std::uintptr_t dwCSGOInput;
extern std::uintptr_t m_iHealth;
extern std::uintptr_t m_iTeamNum;
// Optional schema offsets used by the overlay/ESP (zero when unavailable).
extern std::uintptr_t m_hPlayerPawn;
extern std::uintptr_t m_pGameSceneNode;
extern std::uintptr_t m_vecAbsOrigin;
extern std::uintptr_t m_bDormant;
extern std::uintptr_t m_lifeState;
extern std::uintptr_t m_vecAbsVelocity;
extern std::uintptr_t m_iPing;
extern std::uintptr_t m_pCollision;
extern std::uintptr_t m_vecMins;
extern std::uintptr_t m_vecMaxs;

// Full set of offsets required by the cheat at the current moment.
struct Snapshot {
    std::uintptr_t dwEntityList = 0;
    std::uintptr_t dwGlobalVars = 0;
    std::uintptr_t dwLocalPlayerController = 0;
    std::uintptr_t dwLocalPlayerPawn = 0;
    std::uintptr_t dwViewMatrix = 0;
    std::uintptr_t dwViewAngles = 0;
    std::uintptr_t dwCSGOInput = 0;
    std::uintptr_t m_iHealth = 0;
    std::uintptr_t m_iTeamNum = 0;
    std::uintptr_t m_hPlayerPawn = 0;
    std::uintptr_t m_pGameSceneNode = 0;
    std::uintptr_t m_vecAbsOrigin = 0;
    std::uintptr_t m_bDormant = 0;
    std::uintptr_t m_lifeState = 0;
    std::uintptr_t m_vecAbsVelocity = 0;
    std::uintptr_t m_iPing = 0;
    std::uintptr_t m_pCollision = 0;
    std::uintptr_t m_vecMins = 0;
    std::uintptr_t m_vecMaxs = 0;
    std::string dump_time; // timestamp from cs2-dumper's output header
};

Snapshot capture();
void apply(const Snapshot& snapshot);

// Validates every offset and reports the first problem in `error`.
bool validate_snapshot(const Snapshot& snapshot, std::string* error = nullptr);
bool validate(std::string* error = nullptr);

} // namespace offsets
