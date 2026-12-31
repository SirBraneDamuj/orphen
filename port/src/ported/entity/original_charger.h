#pragma once

// Type 0xA5, s14_e006's two ground enemies, and the two effects they spawn.
//
//   src/FUN_002cb9a8.c   the wrapper: action check, freeze, damage, two cues
//                        off the motion, then the state
//   src/FUN_002cbb30.c   its action check (actions 1/2/3/5/6/7/8, 0x0A, 0x0B)
//   src/FUN_002cbc40.c   its idle default: face slot 0 for 100..199 frames
//   src/FUN_002cbc48.c   its action table. 5 is a coin between 2 and 3
//   src/FUN_002ccb50.c   action 8, and how every attack ends: go home
//   0x00326620           PTR_FUN_00326620, eight state handlers:
//
//      0  FUN_002cbfd8  init: half size, stats, records, bind
//      1  FUN_002cc0f8  turn toward +0x19C and count the hold down
//      2  FUN_002cc1c0  the charge. Turn, then run two units past the target
//                       with a one-unit box live (FUN_002ccbf8, record 0). A
//                       contact turns it 45 degrees aside and it runs on
//      3  FUN_002cc330  the spell: turn, run two units, wind up on animations
//                       0x11 and 0x12 stirring dust, throw four type 0x116
//                       (record 1), and hold animation 0x13 for 100 frames
//      4  FUN_002cc620  action 7, wander
//      5  FUN_002cc868  walk home
//      6  FUN_002cca70  death
//      7  FUN_002ccaf8  the stagger, 30 frames, then home
//
//   src/FUN_002ef1f0.c   throw the four 0x116
//   src/FUN_002eefc0.c   type 0x116: rise for 30 frames, then a Bezier to
//                        where the target stood when it was thrown
//   src/FUN_002e9ab8.c   spawn one type 0x121
//   src/FUN_002e9898.c   type 0x121, a dust puff in three kinds

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/actor_trace.h"
#include "ported/entity/original_entity.h"

#include <cstddef>
#include <cstdint>

namespace orphen::ported::entity
{
  inline constexpr std::uint32_t kFUN_002cb9a8_chargerA5 = 0x002CB9A8;
  inline constexpr std::uint32_t kFUN_002eefc0_chargerShot = 0x002EEFC0;
  inline constexpr std::uint32_t kFUN_002e9898_chargerDust = 0x002E9898;

  void FUN_002cb9a8_charger_a5(OriginalEntity &entity,
                               std::size_t slot,
                               const ActorEnvironment &environment,
                               ActorTrace &trace);

  void FUN_002eefc0_charger_shot(OriginalEntity &entity,
                                 std::size_t slot,
                                 const ActorEnvironment &environment);

  // FUN_002E9AB8(scale, heading, from, point, kind).
  void FUN_002e9ab8_spawn_dust(float scale,
                               float heading,
                               const OriginalEntity &from,
                               float x,
                               float z,
                               float y,
                               std::int8_t kind,
                               const ActorEnvironment &environment);

  void FUN_002e9898_charger_dust(OriginalEntity &entity,
                                 std::size_t slot,
                                 const ActorEnvironment &environment);
} // namespace orphen::ported::entity
