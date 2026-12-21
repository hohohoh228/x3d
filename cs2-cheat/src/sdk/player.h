#pragma once

#include "sdk/entity.h"

namespace sdk {

class Player : public Entity {
public:
    using Entity::Entity;

    // TODO: health, team, position, bones, etc.
};

} // namespace sdk
