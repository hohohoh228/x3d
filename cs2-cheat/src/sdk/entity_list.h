#pragma once

#include <cstdint>

#include "sdk/player.h"

namespace sdk {

class EntityList {
public:
    explicit EntityList(std::uintptr_t address = 0) : address_(address) {}

    Player get_player(int index) const {
        // TODO: resolve entity by index through the entity list.
        (void)index;
        return Player{};
    }

private:
    std::uintptr_t address_ = 0;
};

} // namespace sdk
