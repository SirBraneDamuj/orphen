#pragma once

// Types 0x66 and 0x67, s03_e006's ice spikes: 0x66 stands on the walkways,
// 0x67 hangs (its state 0 turns the hit volume upside down). The scene script's
// init (0x0BA4..0x0C70) retypes placements 16..31 and 41..48 into them, with
// attack power 10 at +0x12C and an attack record in the script blob at +0x198.
//
//   src/FUN_0026d988.c  0x0026D988  0x66's wrapper
//   src/FUN_0026d9e0.c  0x0026D9E0  0x66's break
//   src/FUN_0026dd30.c  0x0026DD30  0x66's state 2
//   src/FUN_0026ddf8.c  0x0026DDF8  0x66's state 3
//   src/FUN_0026e078.c  0x0026E078  0x67's wrapper, the same but for the table
//   src/FUN_0026e0d0.c  0x0026E0D0  0x67's break
//   0x0026DCD0, 0x0026E3C8          state 0 of each
//   0x0026E430, 0x0026E4F8          0x67's states 2 and 3
//   src/FUN_0026e750.c  0x0026E750  cue 0x26B
//
// The four addresses without a name have no src/ file: they are only reached
// through the state tables at 0x00325588 and 0x00325598, so Ghidra made no
// function there. Ported from the disassembly.
//
// **State 0 is what opens the walkways.** The descriptors spawn both types with
// +0x04 = 0xD8, and state 0 makes that 0xC9: bit 0 on, so the entity-entity
// clamps (FUN_00228380 and its three siblings) skip them, and bit 4 off, so the
// hit tests do not. They never block the lead. They hurt instead: state 2 runs
// the model's own hit volume against the pool every frame, and a spike that
// lands five hits, or takes one, shatters.

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/original_entity.h"

#include <cstddef>
#include <cstdint>

namespace orphen::ported::entity
{

  constexpr std::uint32_t kFUN_0026d988_iceSpike66 = 0x0026D988;
  constexpr std::uint32_t kFUN_0026e078_iceSpike67 = 0x0026E078;

  void FUN_0026d988_ice_spike(OriginalEntity &entity,
                              std::size_t slot,
                              const ActorEnvironment &environment);

  void FUN_0026e078_hanging_ice_spike(OriginalEntity &entity,
                                      std::size_t slot,
                                      const ActorEnvironment &environment);

} // namespace orphen::ported::entity
