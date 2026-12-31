#pragma once

// Type 0x89, the two enemies of s14_e046 ("Under the Sand"), and type 0x111,
// what it spits.
//
//   src/FUN_00288b58.c   the wrapper: action check, freeze, damage, the fade in
//                        and out of the ground, the state, then its cues
//   src/FUN_00288e80.c   its action check (actions 1/2/3/5/6/7/8, 0x0A, 0x0B)
//   src/FUN_00288fa0.c   its idle default: face the target for 100..199 frames
//   src/FUN_00288fa8.c   its action table. 5 is a coin between 2 and 3
//   src/FUN_0028a5d8.c   action 8, and how the leech ends early: go home
//   0x00325B18           PTR_FUN_00325b18, nine state handlers:
//
//      0  FUN_002892d8  init: stats, records, bind. It starts by sinking
//      1  FUN_002893f8  turn toward +0x1A0 and count the hold down
//      2  FUN_002894a0  the leech. Dig in (9), swim to two units in front of
//                       the target weaving from side to side (1), come up (10),
//                       hop on its head (0, 2), hold on for 100 frames (6), then
//                       charge record 0 and heal by whatever that took
//      3  FUN_00289b40  the spit (0, 3, 9): one type 0x111, record 1
//      4  FUN_00289c98  action 7, wander
//      5  FUN_00289e50  the hop home after a leech
//      6  FUN_0028a008  dig in, swim home, come up
//      7  FUN_0028a470  dead: hold the last frame, then go
//      8  FUN_0028a540  hit: flinch, then state 6
//
//   src/FUN_0028a700.c   a puff at bone 0x13 every two frames while it is under
//   src/FUN_0028a7b0.c   three puffs round it while it digs
//   src/FUN_002ec4e0.c   spit one 0x111; FUN_002ec6a0 one piece of its trail
//   src/FUN_002ec2d8.c   type 0x111's behaviour
//
// Under the ground it is hidden (+0x08 bit 0), cannot be hit (+0x04 bits 0x11)
// and cannot be targeted (FUN_0023EE20).

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/actor_trace.h"
#include "ported/entity/original_entity.h"

#include <cstddef>
#include <cstdint>

namespace orphen::ported::entity
{
  inline constexpr std::uint32_t kFUN_00288b58_burrower89 = 0x00288B58;
  inline constexpr std::uint32_t kFUN_002ec2d8_burrowerSpit = 0x002EC2D8;

  void FUN_00288b58_burrower_89(OriginalEntity &entity,
                                std::size_t slot,
                                const ActorEnvironment &environment,
                                ActorTrace &trace);
  void FUN_002ec2d8_burrower_spit(OriginalEntity &entity,
                                  std::size_t slot,
                                  const ActorEnvironment &environment);
} // namespace orphen::ported::entity
