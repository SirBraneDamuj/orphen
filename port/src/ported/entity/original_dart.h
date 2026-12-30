#pragma once

// Type 0x61, a trap's dart. s10_e014's plates spawn prop 0x27D and retype it.
//
//   src/FUN_002d1570.c  0x002D1570  all of it
//   src/FUN_002d5a00.c  0x002D5A00  cue 0x26A, the dart breaking
//
// It flies along its facing, spinning, level for two to five seconds (or until
// it meets something) and then slows and drops. A hit, damage to the dart
// itself, or any contact its physics reports ends it in a burst of sparks. Two
// darts that meet take each other out.

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/original_entity.h"

#include <cstddef>
#include <cstdint>

namespace orphen::ported::entity
{

  constexpr std::uint32_t kFUN_002d1570_dart = 0x002D1570;

  void FUN_002d1570_dart(OriginalEntity &entity,
                         std::size_t slot,
                         const ActorEnvironment &environment);

} // namespace orphen::ported::entity
