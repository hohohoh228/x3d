#pragma once

#include <cstdint>
#include <vector>

#include "memory/memory.h"
#include "render/overlay.h"

namespace features {

struct EspInput {
    std::uintptr_t client_base = 0;
    std::uintptr_t local_pawn = 0;
    int local_team = 0;
    int screen_w = 0;
    int screen_h = 0;
};

// Reads the entity list through process memory and projects living players
// onto the overlay. Every read is guarded; missing/unknown offsets simply
// produce an empty list.
void collect_esp(const memory::Memory& mem, const EspInput& in,
                 std::vector<render::EspBox>& out,
                 std::vector<render::OffscreenArrow>& out_arrows);

} // namespace features
