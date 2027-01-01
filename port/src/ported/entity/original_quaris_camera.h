#pragma once

// FUN_002ADF08 (0x002ADF08), the s14_e027 boss's camera director. The same
// machine as FUN_0029ECA8 (original_corridor_camera.h) for a different fight.
//
//    1  behind Orphen, 2 below or above him, looking at the egg
//    5  the egg diving at him (subs 1, 2) or passing (sub 4)
//    6  Orphen jumping to the next platform, three framings
//    9  trailing the egg round its orbit, before the fight
//   10  the fight: over Orphen's shoulder, toward the egg
//   11  the egg sinking, dead
//   12  the egg breaking up -- a path in world space
//
// Shots 2, 4, 7 and 8, and 5's subs 5 and 6, have code in the original and no
// caller: the only test that reaches shot 2 wants 0x0035543A above zero, and
// that word is only ever written 0. They are left out. The state is eight words
// at 0x00355468..0x00355480.
//
// A release rolls the random number generator, for 0x00355448, which way the
// next shot 10 would face. Nothing reads it, but the roll is in the stream.

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/original_entity.h"

#include <cstdint>

namespace orphen::ported::entity
{
  // iGpffffb4fc, the shot that is up, and -1 when there is none.
  std::int32_t DAT_0035546c_quarisCameraShot();

  // A negative `shot` releases the director.
  void FUN_002adf08_quaris_camera(std::int16_t shot,
                                  std::int16_t subShot,
                                  std::int16_t priority,
                                  const OriginalEntity &boss,
                                  const ActorEnvironment &environment);
} // namespace orphen::ported::entity
