#pragma once

// Type 0x99, the skeleton of s14_e013, and types 0xC7..0xD1, its eleven bones.
//
//   src/FUN_002ac458.c  the wrapper (0x99); 0x00326050 its ten states
//   src/FUN_002ac5c8.c  the action check
//   src/FUN_002ac698.c  the attack picker
//   src/FUN_002ac7b8.c  falling to pieces
//   src/FUN_002ad308.c  the wrapper for a bone; 0x00326078 its seven states
//
// States 1 and 7 (0x002ACD28, a bare return), 3 (0x002ACDC0) and 5 (0x002AD0C8)
// of the skeleton and state 5 (0x002AD7F0) of a bone have no function in Ghidra
// and were read from the machine code.
//
// It has one attack: it takes its head off and throws it, and the head comes
// back. When it runs out of HP its body is freed and eleven bones drop where it
// stood; the encounter script respawns it, and the new body lies in wait
// (state 9) while the bones fly up to meet it. So the fight cannot be won by
// killing them -- only event flag 0x3FF, which the scene raises when its real
// target breaks, puts them down for good.

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/original_entity.h"

#include <cstddef>

namespace orphen::ported::entity
{
  inline constexpr std::uint32_t kFUN_002ac458_boneman99 = 0x002AC458;
  inline constexpr std::uint32_t kFUN_002ad308_bonemanBone = 0x002AD308;

  void FUN_002ac458_boneman_99(OriginalEntity &entity,
                               std::size_t slot,
                               const ActorEnvironment &environment,
                               ActorTrace &trace);
  void FUN_002ad308_boneman_bone(OriginalEntity &entity,
                                 std::size_t slot,
                                 const ActorEnvironment &environment,
                                 ActorTrace &trace);
} // namespace orphen::ported::entity
