#pragma once

// Type 0x9C, Quaris's egg, the boss of s14_e027.
//
// Orphen stands on a ring of six floating platforms round a shaft. The egg
// circles it at 4.5, firing beams, and every few passes dives through the
// platform he is on and breaks it; he jumps to the next by himself. When the
// last one goes he hangs in the air, and if the egg touches him then, he falls.
//
//   src/FUN_002aebe0.c   the wrapper
//   src/FUN_002aeec8.c   the action check, and FUN_002af010, the actions
//   0x00326198           thirteen states:
//
//      0  FUN_002af190  init: stats, aura, platforms, seventeen hit bodies
//      1  FUN_002af5e0  the preamble's rise out of the shaft
//      2  FUN_002af6e8  circling, watched from behind (the preamble)
//      3  FUN_002af7d8  hanging still, once Orphen is down
//      4  FUN_002af860  the dive: down through the platform
//      5  FUN_002afc08  the same from below
//      7  FUN_002affc8  circle and shoot, clockwise
//      8  FUN_002b01e8  rise through the arena, shooting
//      9  FUN_002b0648  drop through it, shooting
//     10  FUN_002b0aa8  circle and shoot, the other way
//     11  FUN_002b0cc8  the death. Its last line writes 3000 to script work 0
//
//   src/FUN_002aef70.c   the next state, off a list of thirteen (0x00326178)
//
// 6 is a bare return, and nothing in the game puts the egg in 12, a recoil that
// hands its saved state back (FUN_002b1230); neither is here.
//
// The shield. DAT_00355440 up means a hit that carries an element is ignored
// and one that does not (a plain blow) drops it for 1000 frames, less 100 for
// each blow that lands in that time. Only while it is down can the egg be
// targeted or hurt. original_quaris_aura.h is what it looks like.
//
// The seventeen hit bodies ride its bones and hand it their damage.
//
// Floating rubble (type 0x190) rises past during states 7 and 10 and can be
// targeted too; shooting it clears it and hits whatever is next to it.
//
// The beams: a 0x191 glow on one of the egg's arms, then a 0x1E4 stretched from
// the arm to where Orphen was, then a 0x1E5 burst there, which is what hurts.
// All three types, and 0xB0, do nothing by themselves (0x00239E78).
//
// The player's own jump between platforms is here as well (FUN_002b1568): work
// +0x16F5 is its phase. 2, 6 and 10 are tested and never set.
//
// The original's 0x1918-byte work block (DAT_0035543C) is a struct in the .cpp.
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
  inline constexpr std::uint32_t kFUN_002aebe0_quarisBoss = 0x002AEBE0;

  void FUN_002aebe0_quaris_boss(OriginalEntity &entity,
                                std::size_t slot,
                                const ActorEnvironment &environment,
                                ActorTrace &trace);
} // namespace orphen::ported::entity
