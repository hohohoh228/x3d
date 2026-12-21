#pragma once

#include <cstdint>

#include "memory/memory.h"

namespace features {

struct AimInput {
    std::uintptr_t client_base = 0;
    std::uintptr_t local_pawn = 0;
    int local_team = 0;
    int screen_w = 0;
    int screen_h = 0;
};

struct AimResult {
    bool aimed = false;
    bool wrote = false;
    std::uintptr_t target_pawn = 0;
    float target_yaw = 0.0f;
    float target_pitch = 0.0f;
};

// Returns true while the configured aim key is held.
// key_index: 0 = ALT, 1 = SHIFT, 2 = CTRL.
bool aim_hold_key_down(int key_index);

// Writes view angles only when cfg::aim_enabled is on and the hold key is
// pressed. Team / visibility / FOV / distance filters come from config.h.
// Every memory read is guarded; missing offsets return an empty result.
AimResult run_aimbot(const memory::Memory& mem, const AimInput& in);

} // namespace features
