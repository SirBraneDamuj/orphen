#pragma once

// Type 0x85, the enemy of s14_e038 and five other fights, and its two effects.
//
//   src/FUN_002850b8.c  the wrapper; 0x00325A68 its eleven states
//   src/FUN_002852f0.c  the action check
//   src/FUN_00285490.c  the attack picker, FUN_002853e0 "go to this spot"
//   src/FUN_00286158.c  type 0x1B8, the burst an ice hit on it sets off
//   src/FUN_00286350.c  type 0x1B9, its shot and the trail behind it
//
// States 1 (0x00285828, a bare return), 2 (0x00285830), 3 (0x00285948) and 5
// (0x00285CB0) have no function in Ghidra and were read from the machine code.
//
// It always fights at one of two ranges, and FUN_0023EFF8 picks which: with
// company it stands off and shoots, and as the last enemy standing it leaps to
// 1.4 from its target, bites, and leaps back to where it started. Either way it
// claims the target first, so two never attack the same one.

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/original_entity.h"

#include <cstddef>

namespace orphen::ported::entity
{
  inline constexpr std::uint32_t kFUN_002850b8_leaper85 = 0x002850B8;
  inline constexpr std::uint32_t kFUN_00286158_iceBurst = 0x00286158;
  inline constexpr std::uint32_t kFUN_00286350_leaperShot = 0x00286350;

  void FUN_002850b8_leaper_85(OriginalEntity &entity,
                              std::size_t slot,
                              const ActorEnvironment &environment,
                              ActorTrace &trace);
  void FUN_00286158_ice_burst(OriginalEntity &entity,
                              std::size_t slot,
                              const ActorEnvironment &environment);
  void FUN_00286350_leaper_shot(OriginalEntity &entity,
                                std::size_t slot,
                                const ActorEnvironment &environment);
} // namespace orphen::ported::entity
