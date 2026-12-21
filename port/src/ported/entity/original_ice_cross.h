#pragma once

// Type 0x83, the s14_e032 ice cross -- the four-armed crystal that hangs in the
// air over the ice-floe arena and spins -- and type 0xDC, the shard it fires.
//
//   src/FUN_00283830.c   its entry in the secondary dispatch table
//   src/FUN_002839a0.c   the action check: the record's pending byte
//   src/FUN_00283ab8.c   the action table proper, also every state's exit
//   0x00325A18           PTR_FUN_00325a18, twelve state handlers:
//
//      0     FUN_00283d60  init: stats, attack records, bind, home spot
//      1     FUN_00283e50  idle: spin while animation 5 plays
//      2     0x00283EA0    turn to the target, count +0x62 down, then idle
//      3     0x00283F10    the run-up: fly off at 160 degrees, rising, and
//                          turn until the dive heading is reached
//      4     FUN_00284008  the dive: fall at the target with +0x48 as the
//                          acceleration, sweeping its own box (record 0),
//                          until it has gone past by 90 degrees
//      5     FUN_002842b8  fly home to the spawn point
//      6, 7  FUN_00284480  the volley: spin up and fire a shard off one of
//                          bones 1..4 every 0xF00 ticks; 7 spins down to idle
//      8     FUN_00284740  knocked back, then
//      9     0x002848E8    fly home along a ballistic arc
//      10    FUN_00284a10  dead: tip over and fall, burst on the ground, fade
//      11    FUN_00284ba0  appear: fade in from invisible while spinning down
//
//   src/FUN_00284ca0.c   type 0xDC, the shard: fly along +0x5C/+0x1BC, sweep
//                        its hit volume with the cross's record 1, burst on a
//                        hit or a wall, and drop a shrinking copy of itself
//                        every 0x40 ticks for a trail
//
// +0x158 is the cross's spin (its roll), +0x154 the tip-over when it dies, and
// +0x1BC a bob phase the wrapper sweeps every frame so it floats up and down.
//
// The attack records are DAT_00355D80 and DAT_00355D84, two gp globals the
// init fills with FUN_00216078(type, 0) and (type, 1): the dive's box and the
// shard's sweep.

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/actor_trace.h"
#include "ported/entity/original_entity.h"

#include <cstddef>

namespace orphen::ported::entity
{

  inline constexpr std::uint32_t kFUN_00283830_enemy83 = 0x00283830;
  inline constexpr std::uint32_t kFUN_00284ca0_iceShard = 0x00284CA0;

  // FUN_00283830 (0x00283830), type 0x83.
  void FUN_00283830_ice_cross83(OriginalEntity &entity,
                                std::size_t slot,
                                const ActorEnvironment &environment,
                                ActorTrace &trace);

  // FUN_00284ca0 (0x00284ca0), type 0xDC.
  void FUN_00284ca0_ice_shard(OriginalEntity &entity,
                              std::size_t slot,
                              const ActorEnvironment &environment);

} // namespace orphen::ported::entity
