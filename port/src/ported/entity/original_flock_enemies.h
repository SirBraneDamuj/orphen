#pragma once

// s14_e005's two unported enemies, and the four effect types they spawn.
//
// ================================================================ type 0x7C
//
// **A flock: a leader and its followers.** The scene places three 0x7C; each
// one's state 0 spawns three more beside it, so the fight has twelve.
//
//   src/FUN_00273980.c   the wrapper. Its first test is +0x1AC: a leader runs
//                        the action check, a follower skips it, and both take
//                        damage through FUN_00273610
//   src/FUN_00273a10.c   the leader's action check (actions 1/2/6/7/8/0x11)
//   src/FUN_00273b18.c   its idle default: a *random* heading, not the target
//   src/FUN_00273de0.c   its action table
//   src/FUN_00273610.c   damage, death and the hand-over (below)
//   0x00325818           PTR_FUN_00325818, ten state handlers:
//
//      0  FUN_002740c0  init. A leader binds its record and spawns three
//                       followers 0.4 out (FUN_002751a8); a follower raises
//                       +0x04 bit 0 and goes to state 8
//      1  FUN_00274350  count the hold down, turning
//      2  FUN_002744a8  the dive: rise out of the water to the target's
//                       middle on animation 5, then skim forward on 4 with the
//                       body box live (FUN_00275118, record 0), and drop back
//                       to the record's spawn spot when the timer runs out
//      3  FUN_00274820  action 7, wander off
//      4  FUN_002749e8  the leader's idle: drift, and turn back toward the
//                       spawn spot when more than 2.0 from it
//      5  FUN_00274c78  action 8, go home
//      6  FUN_00274e28  death: keep going until it lands, then fade
//      7  0x00274F58    `jr ra`
//      8  FUN_00274f60  a follower: run a short timer, then FUN_00273c10 --
//                       fly back toward the leader, or join its dive
//      9  FUN_00274218  action 0x11: fade in over 0x319C ticks
//
// **Followers have no record.** Their +0x198 is null, so FUN_0023A958 aims
// them at pool slot 0, and every record read they make goes through
// FUN_00275338 -- which hands a follower its *leader's* +0x198.
//
// **When the leader dies, a follower takes over** (FUN_00273610:58-108). The
// first live follower gets the leader's +0x95, is bound to the same record --
// pending action 0x11 is written first so FUN_0023F8B8 keeps the record's
// action bytes -- is put back at the spawn spot and given a cursor. The rest
// re-point their +0x1A8 at it and snap to its side. The dead leader keeps its
// +0x1AC bit 0 and its +0x198, so until it fades its state 6 holds the record
// busy on the new leader's behalf.
//
// ================================================================ type 0x7D
//
// One per fight, the thing that hovers at the edge of the arena.
//
//   src/FUN_00275358.c   the wrapper: action check, damage, state, then two
//                        cues off the motion
//   src/FUN_00275510.c   its action check (actions 1/2/3/5/6/7/8)
//   src/FUN_00275620.c   its idle default: a coin between strafing (state 5)
//                        and action 6
//   src/FUN_002756e8.c   its action table
//   src/FUN_00276b08.c   go home along a Bezier
//   0x00325840           PTR_FUN_00325840, nine state handlers:
//
//      0  FUN_00275a48  init
//      1  FUN_00275b58  turn, then count the hold down
//      2  FUN_00275c00  the grab: match the target's middle height, close in
//                       while weaving, lunge along an arc onto its bone 10
//                       and hold it for 0x0C80 ticks (record 0)
//      3  FUN_00276208  the drops: arc to a point 2.0 short of the target and
//                       1.5 above it, rain eight drops on it every 160 ticks
//                       (FUN_002e9fd8) and charge record 1 when the clip ends
//      4  FUN_00276518  action 7, wander
//      5  FUN_002766b8  strafe from side to side
//      6  FUN_00276868  fly home
//      7  FUN_00276a08  death
//      8  FUN_00276a98  the stagger, then home
//
// Both of its attacks charge through FUN_00216128 with no test: the state has
// decided the hit lands.
//
// ============================================================ their effects
//
//   types 0xAC/0xAD  LAB_002e9bd0  the two halves a 0x7C breaks into
//   type  0x109      FUN_00239e80  the splash a dive leaves at -0.7
//   type  0x10A      FUN_002e9ea0  one of 0x7D's eight drops

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/actor_trace.h"
#include "ported/entity/original_entity.h"

#include <cstddef>
#include <cstdint>

namespace orphen::ported::entity
{

  inline constexpr std::uint32_t kFUN_00273980_flock7c = 0x00273980;
  inline constexpr std::uint32_t kFUN_00275358_hover7d = 0x00275358;
  inline constexpr std::uint32_t kLAB_002e9bd0_flockDebris = 0x002E9BD0;
  inline constexpr std::uint32_t kFUN_00239e80_endOnClip = 0x00239E80;
  inline constexpr std::uint32_t kFUN_002e9ea0_hoverDrop = 0x002E9EA0;

  // FUN_00273980 (0x00273980), type 0x7C.
  void FUN_00273980_flock7c(OriginalEntity &entity,
                            std::size_t slot,
                            const ActorEnvironment &environment,
                            ActorTrace &trace);

  // FUN_00275358 (0x00275358), type 0x7D.
  void FUN_00275358_hover7d(OriginalEntity &entity,
                            std::size_t slot,
                            const ActorEnvironment &environment,
                            ActorTrace &trace);

  // LAB_002e9bd0, types 0xAC and 0xAD: roll over toward pi, fly forward and
  // sink, and switch to animation 1 when the 0x3C0-tick timer runs out or the
  // body hits something. Freed when animation 1 ends.
  void LAB_002e9bd0_flock_debris(OriginalEntity &entity,
                                 std::size_t slot,
                                 const ActorEnvironment &environment);

  // FUN_00239e80, type 0x109 (and any other type that points at it): free
  // the entity the frame its clip ends.
  void FUN_00239e80_end_on_clip(OriginalEntity &entity,
                                std::size_t slot,
                                const ActorEnvironment &environment);

  // FUN_002e9ea0, type 0x10A: walk the arc, swell to three times its size
  // over the second half, and free itself at the end or on contact.
  void FUN_002e9ea0_hover_drop(OriginalEntity &entity,
                               std::size_t slot,
                               const ActorEnvironment &environment);

} // namespace orphen::ported::entity
