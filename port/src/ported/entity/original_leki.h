#pragma once

// Type 0x16, Leki: Cleo's small blue pet, and the party roster's seventh class.
//
//   src/FUN_0025ade0.c   the wrapper: freeze gate, then the state
//   0x0031E1E8           PTR_LAB_0031e1e8, four states:
//
//      0  LAB_0025abb8  nothing. Where a script spawn sits until it writes +0x60
//      1  FUN_0025ae30  find Cleo and bind. A second Leki destroys itself
//      2  FUN_0025afc0  stand and turn to face her, until she is a unit away
//      3  FUN_0025b060  trot to a spot 0.2 from her. Walked into something five
//                       times with her not drawn and itself off camera: jump there

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/original_entity.h"

#include <cstddef>
#include <cstdint>

namespace orphen::ported::entity
{
  inline constexpr std::uint32_t kFUN_0025ade0_leki = 0x0025ADE0;

  void FUN_0025ade0_leki_update(OriginalEntity &entity,
                                std::size_t slot,
                                const ActorEnvironment &environment);
} // namespace orphen::ported::entity
