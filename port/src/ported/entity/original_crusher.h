#pragma once

// Type 0x60, the block that drops from the ceiling, thuds down and winches
// itself back up. s10_e011, s10_e012 and s10_e021 retype streamed props into it.
//
//   src/FUN_002d1290.c  0x002D1290  all of it
//   src/FUN_002d5a20.c  0x002D5A20  cue 0x25F, the landing
//   src/FUN_002d5a30.c  0x002D5A30  cue 0x25C, every ten frames of the climb
//
// The script's object registers are its timings, in frames: 0x38 (+0x198) the
// rest on the floor, 0x39 (+0x19C) the rest at the top, 0x3A (+0x1A0) a delay
// before the first drop starts to count.
//
//   0  start: falls from here on, home height kept in +0x1A8
//   6  the start delay
//   1  falling, and the only state that hits anything
//   2  resting on the floor
//   3  climbing back; standing on it carries the lead up
//   4  resting at the top
//   5  let go again

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/original_entity.h"

#include <cstddef>
#include <cstdint>

namespace orphen::ported::entity
{

  constexpr std::uint32_t kFUN_002d1290_crusher = 0x002D1290;

  void FUN_002d1290_crusher(OriginalEntity &entity,
                            std::size_t slot,
                            const ActorEnvironment &environment);

} // namespace orphen::ported::entity
