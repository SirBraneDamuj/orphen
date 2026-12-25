#pragma once

// Type 0x5F, s08_e012's swinging blades. The scene script retypes nine streamed
// props into it (0x034F..0x0676) and gives each a top speed (+0x198) and a pull
// (+0x19C); the model is the prop's own.
//
//   src/FUN_002d1050.c  0x002D1050  all of it, there are no states
//   src/FUN_002d5a40.c  0x002D5A40  cue 0x24E, once per pass through the bottom
//
// It swings by its roll, +0x158, and hits with the model's own hit volume. What
// it writes at +0x140..+0x148 is only the size FUN_0020c810 culls it by.

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/original_entity.h"

#include <cstddef>
#include <cstdint>

namespace orphen::ported::entity
{

  constexpr std::uint32_t kFUN_002d1050_pendulum = 0x002D1050;

  void FUN_002d1050_pendulum(OriginalEntity &entity,
                             std::size_t slot,
                             const ActorEnvironment &environment);

} // namespace orphen::ported::entity
