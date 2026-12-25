#pragma once

// Type 0x96, the boss of s14_e024, and the two effects of his great wave.
//
// The fight is a pushing match down a corridor. Orphen stands at y 15 and the
// boss at 29.5; nobody turns. A blow slides Orphen 3.6 units back, a solid hit
// slides the boss 3.6 the other way, and Orphen's distance from (0, 28) is the
// score: past 75 he drops off the end and dies. The boss does not wear down
// the player's hit points so much as run out of corridor.
//
//   src/FUN_0029f960.c   the wrapper, and see "the player" below
//   src/FUN_0029fcd8.c   the action check. Fourteen actions are accepted and
//                        only 14, the script's "start fighting", does anything
//   0x00325EB0           thirteen states:
//
//      0  FUN_0029fe08  init: stats, four hit bodies, the actor record
//      1  FUN_002a0620  idle, before the fight and once Orphen is down
//      2  FUN_002a06b0  wait 600 frames, then pick
//      3  FUN_002a0770  wait +0x62 out, then pick
//      4  FUN_002a0848  wait for Orphen to stop sliding, then pick
//      5  FUN_002a0a10  the charge
//      6  FUN_002a0b68  the walk, half as fast
//      7  FUN_002a0c98  charge to one unit away, wind up, strike
//      8  FUN_002a0e58  walk to one unit away, wind up, strike
//      9  FUN_002a1020  the ground wave
//     10  FUN_002a1180  the opening: roar, great wave, then a ground wave
//     11  FUN_002a1690  the death. Its last line writes 3000 to script work 0
//     12  FUN_002a1c18  the flinch, sliding back
//
//   src/FUN_002a0428.c   the pick, off how much he has left; always the charge
//                        while he is within 30.5 of (0, 28)
//   src/FUN_002a0548.c   the wait after an attack, by the same measure
//
// He can be hurt only in states 2..9 (+0x1C0), and only by a blow whose
// reaction byte is 0x18 or more -- the charged and heavy ones.
//
// The player. While +0x94 is set the wrapper owns more than the boss:
//   - Orphen's pending action is 0x0B (parked) on any frame he is not drawn,
//     and while he slides. Work +0xA6 is that slide: 2 sliding, 9 hand back.
//   - his upward velocity is clamped to zero, so he cannot jump.
//   - the smear, roll and zoom are reset every frame, then the camera director
//     (original_corridor_camera.h) sets what its shot wants.
//   - DAT_0035521D is raised once he is past 15.5. The scene module reads it
//     and bars the walk home until then.
//
// Pieces: type 0xF7 and 0xF9 are the damage shells that appear on bone 5 below
// 60% and 40%, each with a 0xF8 / 0xFA fragment that falls off and fades.
//
//   src/FUN_002ee288.c   type 0x12C, the great wave's ring
//   src/FUN_002ee5c8.c   type 0x12D, the flame pieces it scatters
//
// The original's 0x160-byte work block (DAT_00355DBC) is a struct in the .cpp.
// FUN_0023BBD8, the pad rumble, has no counterpart in the port. FUN_0023DB50,
// the last call of the wrapper, pumps a counter (0x00354E8E) nothing in this
// fight raises.

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/actor_trace.h"
#include "ported/entity/original_entity.h"

#include <cstddef>
#include <cstdint>

namespace orphen::ported::entity
{
  inline constexpr std::uint32_t kFUN_0029f960_corridorBoss = 0x0029F960;
  inline constexpr std::uint32_t kFUN_002ee288_waveRing = 0x002EE288;
  inline constexpr std::uint32_t kFUN_002ee5c8_waveFlame = 0x002EE5C8;

  void FUN_0029f960_corridor_boss(OriginalEntity &entity,
                                  std::size_t slot,
                                  const ActorEnvironment &environment,
                                  ActorTrace &trace);
  void FUN_002ee288_wave_ring(OriginalEntity &entity,
                              std::size_t slot,
                              const ActorEnvironment &environment);
  void FUN_002ee5c8_wave_flame(OriginalEntity &entity,
                               std::size_t slot,
                               const ActorEnvironment &environment);
} // namespace orphen::ported::entity
