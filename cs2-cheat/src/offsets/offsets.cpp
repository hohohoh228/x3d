#include "offsets/offsets.h"

namespace offsets {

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

Snapshot capture() {
    Snapshot snapshot;
    snapshot.dwEntityList = dwEntityList;
    snapshot.dwGlobalVars = dwGlobalVars;
    snapshot.dwLocalPlayerController = dwLocalPlayerController;
    snapshot.dwLocalPlayerPawn = dwLocalPlayerPawn;
    snapshot.dwViewMatrix = dwViewMatrix;
    snapshot.dwViewAngles = dwViewAngles;
    snapshot.dwCSGOInput = dwCSGOInput;
    snapshot.m_iHealth = m_iHealth;
    snapshot.m_iTeamNum = m_iTeamNum;
    snapshot.m_hPlayerPawn = m_hPlayerPawn;
    snapshot.m_pGameSceneNode = m_pGameSceneNode;
    snapshot.m_vecAbsOrigin = m_vecAbsOrigin;
    snapshot.m_bDormant = m_bDormant;
    snapshot.m_lifeState = m_lifeState;
    snapshot.m_vecAbsVelocity = m_vecAbsVelocity;
    snapshot.m_iPing = m_iPing;
    snapshot.m_pCollision = m_pCollision;
    snapshot.m_vecMins = m_vecMins;
    snapshot.m_vecMaxs = m_vecMaxs;
    return snapshot;
}

void apply(const Snapshot& snapshot) {
    dwEntityList = snapshot.dwEntityList;
    dwGlobalVars = snapshot.dwGlobalVars;
    dwLocalPlayerController = snapshot.dwLocalPlayerController;
    dwLocalPlayerPawn = snapshot.dwLocalPlayerPawn;
    dwViewMatrix = snapshot.dwViewMatrix;
    dwViewAngles = snapshot.dwViewAngles;
    dwCSGOInput = snapshot.dwCSGOInput;
    m_iHealth = snapshot.m_iHealth;
    m_iTeamNum = snapshot.m_iTeamNum;
    m_hPlayerPawn = snapshot.m_hPlayerPawn;
    m_pGameSceneNode = snapshot.m_pGameSceneNode;
    m_vecAbsOrigin = snapshot.m_vecAbsOrigin;
    m_bDormant = snapshot.m_bDormant;
    m_lifeState = snapshot.m_lifeState;
    m_vecAbsVelocity = snapshot.m_vecAbsVelocity;
    m_iPing = snapshot.m_iPing;
    m_pCollision = snapshot.m_pCollision;
    m_vecMins = snapshot.m_vecMins;
    m_vecMaxs = snapshot.m_vecMaxs;
}

namespace {

bool fail(std::string* error, const std::string& message) {
    if (error) *error = message;
    return false;
}

bool check_rva(std::uintptr_t value, const char* name, std::string* error) {
    if (value == 0) return fail(error, std::string(name) + " is missing");
    if (value < 0x1000 || value > 0x8000000) {
        return fail(error, std::string(name) + " looks invalid");
    }
    return true;
}

bool check_schema(std::uintptr_t value, const char* name, std::string* error) {
    if (value == 0) return fail(error, std::string(name) + " is missing");
    if (value > 0x10000) return fail(error, std::string(name) + " looks invalid");
    return true;
}

} // namespace

bool validate_snapshot(const Snapshot& snapshot, std::string* error) {
    if (!check_rva(snapshot.dwEntityList, "dwEntityList", error)) return false;
    if (!check_rva(snapshot.dwLocalPlayerController, "dwLocalPlayerController", error)) return false;
    if (!check_rva(snapshot.dwLocalPlayerPawn, "dwLocalPlayerPawn", error)) return false;
    if (!check_rva(snapshot.dwViewMatrix, "dwViewMatrix", error)) return false;
    if (!check_schema(snapshot.m_iHealth, "m_iHealth", error)) return false;
    if (!check_schema(snapshot.m_iTeamNum, "m_iTeamNum", error)) return false;
    // Optional overlay fields: validated only when present.
    struct OptionalCheck { std::uintptr_t value; const char* name; };
    const OptionalCheck optional[] = {
        {snapshot.m_hPlayerPawn, "m_hPlayerPawn"},
        {snapshot.m_pGameSceneNode, "m_pGameSceneNode"},
        {snapshot.m_vecAbsOrigin, "m_vecAbsOrigin"},
        {snapshot.m_bDormant, "m_bDormant"},
        {snapshot.m_lifeState, "m_lifeState"},
        {snapshot.m_vecAbsVelocity, "m_vecAbsVelocity"},
        {snapshot.m_iPing, "m_iPing"},
        {snapshot.m_pCollision, "m_pCollision"},
        {snapshot.m_vecMins, "m_vecMins"},
        {snapshot.m_vecMaxs, "m_vecMaxs"},
    };
    for (const OptionalCheck& field : optional) {
        if (field.value != 0 && !check_schema(field.value, field.name, error)) return false;
    }
    if (snapshot.dwGlobalVars != 0 && !check_rva(snapshot.dwGlobalVars, "dwGlobalVars", error)) {
        return false;
    }
    if (snapshot.dwViewAngles != 0 && !check_rva(snapshot.dwViewAngles, "dwViewAngles", error)) {
        return false;
    }
    if (snapshot.dwCSGOInput != 0 && !check_rva(snapshot.dwCSGOInput, "dwCSGOInput", error)) {
        return false;
    }
    return true;
}

bool validate(std::string* error) {
    return validate_snapshot(capture(), error);
}

} // namespace offsets
