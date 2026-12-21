#pragma once

// Type 0x8D, the s14_e032 grabber -- the many-armed thing on the ice floe that
// leaps onto a party member and either carries them up and throws them or
// lands on them -- and type 0x115, the sparks the landing throws.
//
//   src/FUN_0028d560.c   its entry in the secondary dispatch table
//   src/FUN_0028d700.c   the action check: the record's pending byte
//   src/FUN_0028d818.c   the action table (and FUN_0028d810, its "6" entry,
//                        which is the idle default)
//   src/FUN_0028f078.c   "go home": every attack's exit
//   0x00325BB0           PTR_FUN_00325bb0, nine state handlers:
//
//      0     FUN_0028dc08  init: stats, attack records, bind
//      1     FUN_0028dd18  turn to +0x19C and wait out +0x62
//      2     FUN_0028ddc0  the bite: arc in, then animation 6 sweeps record 0
//      3     FUN_0028e090  the carry: arc in, leap on (0x0D), seize (0x0E),
//                          rise (0x0F), throw (0x10) -- record 1 on release
//      4     FUN_0028e6e0  the stomp: arc in, leap on (0x0B), land (0x0C),
//                          sparks off eight bones, record 2 if still within 1.0
//      5     FUN_0028ebe8  wander: walk toward +0x3C/+0x40, or along +0x19C
//      6     FUN_0028ed88  fly home along the arc FUN_0028f078 laid
//      7     FUN_0028ef40  dead: hold the last frame for 0xC80 ticks, then fade
//      8     FUN_0028f008  hit: play the flinch, then go home
//
// **Only one enemy may be on a party member at a time.** FUN_00249520 writes
// the attacker's slot into the halfword at 0x0031D39E + victim.+0x95 * 100 --
// the party record's +0x3A -- and refuses when somebody already holds it;
// FUN_002495a0 clears it again on the way out. The bite, the carry and the
// stomp all claim before they start, and a refused claim leaves the order
// unanswered.
//
//   src/FUN_002ed240.c   one spark, type 0x115, off a bone
//   src/FUN_002ed120.c   type 0x115's behaviour: grow, blink, expire

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/actor_trace.h"
#include "ported/entity/original_entity.h"

#include <cstddef>

namespace orphen::ported::entity
{

  inline constexpr std::uint32_t kFUN_0028d560_enemy8d = 0x0028D560;
  inline constexpr std::uint32_t kFUN_002ed120_stompSpark = 0x002ED120;

  // FUN_0028d560 (0x0028d560), type 0x8D.
  void FUN_0028d560_grabber8d(OriginalEntity &entity,
                              std::size_t slot,
                              const ActorEnvironment &environment,
                              ActorTrace &trace);

  // FUN_002ed120 (0x002ed120), type 0x115.
  void FUN_002ed120_stomp_spark(OriginalEntity &entity,
                                std::size_t slot,
                                const ActorEnvironment &environment);

} // namespace orphen::ported::entity
