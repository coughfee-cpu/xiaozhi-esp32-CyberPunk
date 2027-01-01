// Compiles the header-only RPG v2 contract (world topology, loot tables, SD
// paths) into the firmware so CI checks it under the board's -Werror / C++23
// flags, not just the host tests. No code or data of its own: the tables are
// constexpr and the static_asserts live in the headers. PR B replaces this
// with the engine that includes them.
#include "rpg_asset_paths.h"
#include "rpg_loot_types.h"
#include "rpg_sprite_bin.h"
#include "rpg_world_defs.h"

namespace rpg::v2 {

static_assert(kZones == 30 && kHuntMaps == 23, "1 hub + 6 camps + 23 hunting maps");
static_assert(LootTierOf(Hub()) == 0, "nothing drops in the hub");
static_assert(SpriteFileBytes(1, 1) == kSpriteHeaderBytes + 2 + 1, "RPGS v1 layout");

}  // namespace rpg::v2
