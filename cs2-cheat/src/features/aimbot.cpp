#include "offsets/offsets.h"
#include "sdk/entity_list.h"
#include "sdk/player.h"

namespace features {

void run_aimbot(const sdk::Player& local_player, const sdk::EntityList& entities) {
    // TODO: target selection and aim assist.
    (void)local_player;
    (void)entities;
    (void)offsets::dwLocalPlayerPawn;
}

} // namespace features
