#pragma once

// The elemental field objects -- the smoke clouds, flame pillars and healing
// motes a battle arena is dressed with, which the player can lock onto and
// destroy like any enemy.
//
//   src/FUN_002f0608.c  the spawn hook: it *retypes* the entity
//   src/FUN_002f0810.c  types 0x6E..0x72's handler (below)
//   src/FUN_002f08f8.c  their state 0, the one that gets hit
//   0x002F08B8          type 0x74's handler (below)
//   src/FUN_0025e7c0.c  the caller, from the map's object placement table
//   src/FUN_002484d0.c  type 0x6D, the Lamp (below)
//
// == Why one of these is not the type it was spawned as ==
//
// FUN_0025E7C0 turns a group-4 placement into type `(id - 1) + 0x373`, which
// for s14_e012's record #104 is 0x37C -- a plain streamed prop as far as the
// spawn is concerned. FUN_002F0608 then looks that type up in SCR.BIN 0xBD
// (FUN_0025BA98) and reads the row's `+0x27` **kind** byte, and if the kind is
// 1..9 it overwrites the entity's own type id with `kind + 0x6B`:
//
//   kind 1 -> 0x6C Candlestick     kind 5 -> 0x70 Electric Element
//   kind 2 -> 0x6D Lamp            kind 6 -> 0x71 Wind Element
//   kind 3 -> 0x6E Fire Element    kind 7 -> 0x72 Darkness Element
//   kind 4 -> 0x6F Water Element   kind 8 -> 0x73 Healing Element
//                                  kind 9 -> 0x74 the elemental field effects
//
// Those are the names in SCR.BIN 0xBF **group 2**, and 0x6C..0x73 is exactly
// the band FUN_002334E8 scans that group for. So the retype is what makes the
// target readout say "Darkness Element" rather than 'ankokudamege', the
// internal name of the 0xBD row it came from. The original type is kept at
// +0x19E; nothing in the port reads it back yet.
//
// A kind of 0, 10..13, 0x0E or 0x0F is not an element at all: FUN_002F0608
// returns false and its caller falls through to the ordinary streamed-prop
// setup.
//
// == The damage table ==
//
// DAT_0058B970 is four bytes per type id, and FUN_002F0608 is the only thing
// that fills it. FUN_002F08F8 passes `&DAT_0058B970 + type * 4` straight to the
// hit test as the parameter block for the damage this object deals, so the
// entity carries no copy of it -- two objects of the same type share one row.

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/actor_trace.h"
#include "ported/entity/original_entity.h"
#include "ported/resource/character_stats.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace orphen::ported::entity
{

  // DAT_0058B970. The array runs up to the entity pool at 0x0058BEB0, which is
  // 0x540 bytes -- 336 rows -- and the retyped ids all land near 0x70, so the
  // reachable part is tiny. Sized for the whole thing anyway, because the index
  // is the entity's type id and nothing clamps it.
  struct ElementDamageTable
  {
    struct Row
    {
      std::uint16_t elementMask = 0; // +0x00: 1 << the element index
      std::uint8_t power = 0;        // +0x02: that element's byte in the stat tail
      std::uint8_t byte03 = 0;       // +0x03: the row's +0x08
    };
    static constexpr std::size_t kRowCount = 0x540 / 4;
    std::array<Row, kRowCount> rows{};

    void clear() { rows.fill(Row{}); }
  };

  // FUN_002F0608 (0x002f0608). `record` is what FUN_0025BA98 fetched for the
  // entity's *current* type id. Returns true when the entity was an element and
  // has been set up -- the caller then skips its own descriptor pass, which is
  // what the original's `goto` does.
  bool FUN_002f0608_element_object(OriginalEntity &entity,
                                   const orphen::ported::resource::StatRecord &record,
                                   ElementDamageTable &damage);

  // == Types 0x6E..0x72, the element objects ==
  //
  //   0x002F11E0..0x002F1200  the five types' primary-table entries, each a
  //                           bare `j FUN_002F0810`
  //   src/FUN_002f0810.c      +0x04 |= 1, PTR_FUN_00326EF8[state], +0xBE = 0
  //   src/FUN_002f08f8.c      state 0: standing
  //   0x002F0EB8              state 1: spent -- fade out, wait, then
  //   0x002F0F50              state 2: fade back in, then state 0
  //
  // The first hit does not hurt it so much as use it: one hit point, animation
  // 2, +0x02 trades bit 8 (a target for the party) for 0x1000 (a hazard to the
  // enemy side), and +0x04 gains 0x10 so nothing hits it again while it works.
  // Through animation 2 it sweeps a 1.5 box with its DAT_0058B970 row -- so a
  // Fire Element burns whoever stands in it, and puts a type 0x122 burst on
  // the first five. When the animation ends it fades out over 0x319C/20 ticks
  // and stays hidden for +0x62 * 0x780 ticks, then fades back in and is a
  // target again. The last hit point destroys it instead of fading.
  //
  // In an ordinary battle (no boss marker table) it also takes itself out of
  // the target list while spent: FUN_0023EE20 / FUN_0023EE88.
  //
  // **Not ported:** a victim of type 0x9F is handed to the battle camera
  // through DAT_00354E84 (the reaction shot FUN_0023C340 swings onto), with
  // key-ons 0x1C4 and 0x1B7 -- both only while that slot is empty, and the
  // port does not model the slot, so neither half is here. No type 0x9F
  // fights beside an element in any battle reached so far.
  inline constexpr std::uint32_t kFUN_002f0810_element = 0x002F0810;
  void FUN_002f0810_element(OriginalEntity &entity,
                            std::size_t slot,
                            const ActorEnvironment &environment,
                            ActorTrace &trace);

  // == Type 0x73, the Healing Element ==
  //
  //   0x002F1208          its primary-table entry, `j FUN_002F0860`
  //   src/FUN_002f0860.c  +0x94 == 100: a glow, gone when its animation ends.
  //                       Otherwise PTR_FUN_00326F08[state]
  //   src/FUN_002f0bc8.c  state 0: standing
  //   0x002F0EB8, 0x002F0F50  states 1 and 2, the ones above
  //
  // Hitting it spends one hit point like the others, but when animation 1 ends
  // it gives every living party member +0x12C hit points, up to their maximum,
  // cuts short whatever status aura they wear, and leaves a glow on them: a
  // copy of its own prop on animation 3, which is this same type with +0x94 at
  // 100. FUN_002F0BC8 then does the same for three entity pointers at
  // DAT_00326F50; they are zero in the ELF and no instruction writes them, so
  // that loop is left out.
  inline constexpr std::uint32_t kFUN_002f0860_healingElement = 0x002F0860;
  void FUN_002f0860_healing_element(OriginalEntity &entity,
                                    std::size_t slot,
                                    const ActorEnvironment &environment,
                                    ActorTrace &trace);

  // == Type 0x74, the elemental field effects ==
  //
  //   0x002F1210              its primary-table entry, `j FUN_002F08B8`
  //   0x002F08B8              +0x04 |= 0x11, PTR_LAB_00326F18[state]
  //   0x002F1000  state 0     shown; when +0x198 has run out and the
  //                           animation ends, start fading
  //   0x002F1050  state 1     fade out and stay hidden until the summon id
  //                           DAT_0031DA1E equals +0x12A
  //   0x002F1120  state 2     animation 1, fade in, +0x198 = +0x62 * 0x780,
  //                           state 0
  //
  // +0x12A is a summon id here, not hit points: s14_e032 places three groups
  // of four with 1, 6 and 4 -- the ids FUN_002DF018, FUN_002E65D0 and
  // FUN_002E01F8 arm DAT_0031DA1E with -- so a field of crystals rises only
  // while the matching summon is out.
  inline constexpr std::uint32_t kFUN_002f08b8_fieldEffect = 0x002F08B8;
  void FUN_002f08b8_field_effect(OriginalEntity &entity,
                                 std::size_t slot,
                                 const ActorEnvironment &environment,
                                 ActorTrace &trace);

  // == Type 0x6D, the Lamp ==
  //
  //   0x002F11C8  the type's entry in the primary table. Five instructions:
  //               +0x02 &= 0xFE7F, then `j FUN_002484D0`.
  //   src/FUN_002484d0.c  the lamp itself
  //
  // s14_e003's two hanging lanterns are placed as streamed prop 0x287 with a
  // negative tag, so the placement walk binds them into the actor table with
  // one hit point; the scene's init entry then writes type 0x6D over them
  // (opcode 0x77, register 0). The model stays 0x287's.
  //
  // +0x94 is the phase. 0 and 1 hang: every frame the lamp offers +0x02 bit 8
  // (a target for the player's side) unless it already carries 0x1000, and
  // pins its body to 1.0. The first frame anything leaves damage in +0xBE it
  // drops: hit points to zero, +0x02 trades bit 8 for 0x1000 so it now hurts
  // the enemy side, +0x04 loses bit 8 (gravity back on) and gains 0x10 (no
  // longer a victim), animation 4, phase 100. Phase 100 waits for FUN_002262C0
  // to report +0x0C bit 4, standing on ground, then arms a 1200-frame timer;
  // phase 101 rings ten type 0x47 flames round it; phase 102 sweeps its own hit
  // volume against the pool every frame with DAT_00354F88's parameters until
  // the timer runs out and it frees itself. The flames go with it: a 0x47
  // frees itself once its +0x198 parent's type reads 0 (original_breakable_prop.h).
  void FUN_002f11c8_lamp(OriginalEntity &entity,
                         std::size_t slot,
                         const ActorEnvironment &environment);

  // == Type 0x6C, the brazier ==
  //
  //   0x002F11B0  the table entry: +0x02 &= 0xFE7F, then `j FUN_00248888`
  //   src/FUN_00248888.c  the brazier itself
  //
  // s14_e006's records 0x51 and 0x52. Struck, it burns for 1200 frames: ten
  // type 0x47 flames, a red light, and iGpffffb5c8 naming it, which is what
  // draws a swarm in (original_bug_swarm.h). Flames, body and light all shrink
  // with the time left. Struck again while lit it starts over.
  inline constexpr std::uint32_t kLAB_002f11b0_brazier = 0x002F11B0;
  void FUN_00248888_brazier(OriginalEntity &entity,
                            std::size_t slot,
                            const ActorEnvironment &environment);

  // FUN_002D6CE0(scaleX, scaleZ, animation, position): a type 0x122 burst,
  // drawn on top (+0x08 |= 0x4040) with its ground pinned to the point's
  // height. The position is in entity field order, +0x20/+0x24/+0x28, the
  // last one the height. Returns the slot, or -1 when the pool is full.
  std::int32_t FUN_002d6ce0_spawn_burst(float scaleX,
                                        float scaleZ,
                                        std::uint16_t animation,
                                        float x,
                                        float y,
                                        float z,
                                        const ActorEnvironment &environment);

  // LAB_00239F80, type 0x122's handler. No Ghidra function; six instructions:
  // `if (+0x94 == 0) +0x94 += 1; if (+0x06 & 1) FUN_00265EC0`.
  void LAB_00239f80_burst(OriginalEntity &entity,
                          std::size_t slot,
                          const ActorEnvironment &environment);

} // namespace orphen::ported::entity
