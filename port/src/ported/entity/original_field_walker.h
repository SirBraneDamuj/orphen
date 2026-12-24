#pragma once

// Type 0x63, the monster that patrols s03_e003's upper platforms.
//
//   0x002D5A50           its entry in the primary table (no src/ file)
//   0x00326A48           nine state handlers:
//
//      0     FUN_002d5e48  init: load the attack record, start walking
//      1     0x002D5E90    transfixed by a lure, until the lure is gone
//      2     FUN_002d5ec0  idle: animation 3 then 4, or 5 alone
//      3     0x002D5F58    walk, turning away from edges, walls and bodies
//      4     FUN_002d6220  attack: aim, then sweep the animated hit volume
//      5     FUN_002d6308  hop back when the player is too close to strike
//      6, 7  FUN_002d63f8  knocked back, hard or light
//      8     FUN_002d64a8  death: finish the fall, hand over to the fade
//
// It never hunts. It notices the player only within 1.75 units, on its own
// level, and turns before it attacks if they are more than 60 degrees off.
// The scene keeps it on its platform with object register 0x0B, the terrain
// it is required to stand on.
//
// State 1 is unreachable in the port. FUN_002CDC58 looks for a lure among the
// slots registered in DAT_00326A28, and only FUN_002D5238 and FUN_002D5568
// register any; neither is ported.

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/actor_trace.h"
#include "ported/entity/original_entity.h"

#include <cstddef>

namespace orphen::ported::entity
{

  inline constexpr std::uint32_t kLAB_002d5a50_walker63 = 0x002D5A50;

  void LAB_002d5a50_walker63(OriginalEntity &entity,
                             std::size_t slot,
                             const ActorEnvironment &environment,
                             ActorTrace &trace);

} // namespace orphen::ported::entity
