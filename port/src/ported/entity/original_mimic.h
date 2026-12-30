#pragma once

// Type 0x82, the mimic: s08_e017's biting treasure chests.
//
//   src/FUN_00282588.c   its entry in the secondary table
//   0x003259E8           twelve state handlers:
//
//      0   FUN_002826f8  init: stats, attack record, start watching
//      1   0x002827A0    wander, turning away from walls and bodies (no src/ file)
//      2   FUN_00282ab0  chase the player
//      3   FUN_00282c30  stand shut (animation 0)
//      4   FUN_00282d48  stand after a lunge (animation 1)
//      5   FUN_00282e60  leap on: bite, ride the player for 60 frames, bite again
//      6   FUN_002832b8  lunge: bite, hold on until the clip ends, bite again
//      7   FUN_00283608  hurt
//      8   0x002836B0    death: hold the clip's fourth key (no src/ file)
//      9   0x00283700    death: fade out, free the slot (no src/ file)
//      10  FUN_00283730  hop off the player
//      11  FUN_002837e8  transfixed by a lure
//
// It does nothing until the player stands within 1 unit of it, and then only on
// a 10% (state 3) or 5% (state 4) roll a frame. State 1 is reached only from
// state 10, after a bite.
//
// State 11 is unreachable in the port for the same reason as type 0x63's
// state 1: nothing ported registers a lure (original_field_walker.h).

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/actor_trace.h"
#include "ported/entity/original_entity.h"

#include <cstddef>

namespace orphen::ported::entity
{

  inline constexpr std::uint32_t kFUN_00282588_mimic82 = 0x00282588;

  void FUN_00282588_mimic82(OriginalEntity &entity,
                            std::size_t slot,
                            const ActorEnvironment &environment,
                            ActorTrace &trace);

} // namespace orphen::ported::entity
