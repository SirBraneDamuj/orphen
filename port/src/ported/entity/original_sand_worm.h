#pragma once

// Type 0x64, the sand worm: s04_e031, s05_e063, s05_e064 and s05_e065.
//
//   src/FUN_002cec58.c   its entry in the primary table
//   0x00326698           thirteen state handlers:
//
//      0   FUN_002cee00  init: stats, attack record, 0.6 scale
//      1   0x002CEE90    transfixed by a lure (no src/ file)
//      2   0x002CEEC8    idle, turning to a new heading (no src/ file)
//      3   0x002CEFB8    crawl, under the sand or on it, looking for the player
//      4   FUN_002cf448  come up and take aim
//      5   FUN_002cf5a8  rear back, then launch
//      6   FUN_002cf6f8  in the air
//      7   FUN_002cf900  clinging to the player, who moves at half speed
//      8   0x002CFB50    let go: the damage is done, tumble away (no src/ file)
//      9   FUN_002cfc60  hurt
//      10  0x002CFCA8    death: play the clip out (no src/ file)
//      11  0x002CFCD8    death: fade, free the slot (no src/ file)
//      12  FUN_002cfd18  face the player and leap when they land
//
// State -1 waits off screen and starts over once the camera is not on it. A
// script puts a worm there, or in 12; no state does.
//
// +0x08 bit 0 hides it: that is "under the sand". It can be hit either way.
//
// State 1 is unreachable in the port: nothing ported registers a lure
// (original_field_walker.h).

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/actor_trace.h"
#include "ported/entity/original_entity.h"

#include <cstddef>

namespace orphen::ported::entity
{

  inline constexpr std::uint32_t kFUN_002cec58_sandWorm64 = 0x002CEC58;

  void FUN_002cec58_sandWorm64(OriginalEntity &entity,
                               std::size_t slot,
                               const ActorEnvironment &environment,
                               ActorTrace &trace);

} // namespace orphen::ported::entity
