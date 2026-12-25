#pragma once

// FUN_0029ECA8 (0x0029ECA8), the s14_e024 boss's camera director. The same
// machine as FUN_00298160 (original_mast_camera.h) for a different fight.
//
//    0  the boss: close on his head (sub 1), or from down the corridor (sub 2)
//    4  Orphen sliding back from a hit, three framings, sub rolled per hit
//    7  his death, falling back      -- a path, relative to the boss
//    8  his death, on the floor      -- a path, relative to the boss
//    9  the fight: over Orphen's shoulder, swaying ten degrees either way
//   10  the great wave going up      -- a path in world space
//   11  the opening roar             -- a path in world space
//   12  the opening roar, on his root bone
//
// 1, 2, 3, 5 and 6 are bare returns in the original. The state is eight words
// at 0x00355360..0x00355380. `uGpffffb6ec` is not modelled; see
// original_boss_camera.h.

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/original_entity.h"

#include <cstdint>

namespace orphen::ported::entity
{
  // DAT_00355378: which way shot 9 is swaying, 1 or 2. The states hand it back
  // as the sub-shot.
  std::uint8_t DAT_00355378_corridorCameraSide();

  // A negative `shot` releases the director. `slot` is the boss's pool slot.
  void FUN_0029eca8_corridor_camera(std::int16_t shot,
                                    std::int16_t subShot,
                                    std::int16_t priority,
                                    const OriginalEntity &boss,
                                    std::size_t slot,
                                    const ActorEnvironment &environment);
} // namespace orphen::ported::entity
