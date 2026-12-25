#pragma once

// The bosses' death flash. Shared: the s14_e002 mast boss (type 0x95) and the
// s14_e024 corridor boss (type 0x96) both arm and step the same five globals.
//
//   src/FUN_0023abb0.c   arm it, with a packed RGB
//   src/FUN_0023abd0.c   step it: six phases ramping the full-screen overlay
//                        up to full, down, back to half, and off, shaking the
//                        camera throughout
//
// FUN_0023BBD8, the pad rumble both call, has no counterpart in the port.

#include "ported/entity/actor_frame_update.h"

#include <cstdint>

namespace orphen::ported::entity
{
  void FUN_0023abb0_arm_white_out(std::uint32_t colour);

  // True once, on the frame the last phase runs out.
  bool FUN_0023abd0_step_white_out(const ActorEnvironment &environment);
} // namespace orphen::ported::entity
