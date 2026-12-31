#pragma once

// The swarms: type 0x87, the flying bugs, type 0x86, the ones that run along
// the ground, and the type 0x192 "rider" either kind follows. s14_e006 has two
// swarms of fifteen 0x87; s14_e020, e035, e048 and e056 have 0x86.
//
// **The enemy is the rider, not the bugs.** It is an invisible entity spawned
// as the encounter data loads, one per kind-0 path record, and it is what the
// actor record binds to -- so it is what the player targets and what the
// battle script orders about. Its hit points are the number of bugs left.
//
//   src/FUN_002d8808.c   spawn a rider on its path record
//   src/FUN_002d73e8.c   type 0x192. +0x19A naming itself is a rider; naming
//                        anything else is a target cursor (actor_frame_update)
//   src/FUN_002d7d18.c   a kind-1 rider in the fight (below)
//
// What the rider does:
//
//   action 7      lap the path
//   actions 2-5   circle the target, half a unit out. Each bug that reaches
//                 the rider dusts it and counts one; at ten the target is
//                 dusted for 150 frames. **If the target starts an attack or a
//                 spell in that time the dust goes off** under it: a three-unit
//                 box, attack record 0 of type 0x87, reaction 0x1E
//   action 8      go back to where the path was left, then 7
//   a lit brazier (type 0x6C, iGpffffb5c8) beats all of them: the rider sits
//                 half a unit over it, busy, until it goes out
//
// And a bug:
//
//   src/FUN_002875c0.c   the wrapper. A dead bug takes one off the path
//                        record's count and frees itself
//   src/FUN_00287660.c   state 0. The placed bug copies itself until there are
//                        as many as the path record says
//   src/FUN_00287800.c   state 1. The first bug to find the record's +0x1A
//                        empty leads, circling the rider; the rest chase it
//                        with a wobble
//
// The dust is a pool of its own at DAT_00573A30:
//
//   src/FUN_00287cc0.c   spawn
//   src/FUN_00288368.c   step and draw, called at the top of FUN_0023FD30
//   src/FUN_00288590.c   one entry
//
// Type 0x86, s14_e056's:
//
//   src/FUN_00286e18.c   the wrapper. The touch cooldown, then as 0x87's
//   src/FUN_00286f70.c   state 0, the same self-copying
//   src/FUN_00287108.c   state 1. Leads or chases as an 0x87 does, but on the
//                        ground, and each one hits by touching: attack record 0
//                        with the reaction set to 0x1E
//   src/FUN_002d8398.c   its rider (+0x94 == 2, written by the first 0x86 to
//                        find it). Actions 7 and 8 only: it never goes after
//                        anyone. A touch raises its +0x60 and nobody else in
//                        the swarm can hit until it clears, up to 120 frames
//
// and the wake each one throws up on motion event 4, a pool at DAT_00355D94:
//
//   src/FUN_00286678.c   spawn
//   src/FUN_00286780.c   the walk and the matrices
//   src/FUN_002869d8.c   one entry
//   src/FUN_00286d30.c   its quad

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/actor_trace.h"
#include "ported/entity/original_entity.h"
#include "ported/psm2/psm2_runtime.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>

namespace orphen::ported::entity
{
  inline constexpr std::uint32_t kFUN_00286e18_runner86 = 0x00286E18;
  inline constexpr std::uint32_t kFUN_002875c0_bug87 = 0x002875C0;

  // FUN_002D8808. `path` is the kind-0 path record's script offset. Returns
  // the rider's pool slot, or -1 when the pool is full.
  std::int32_t FUN_002d8808_spawn_rider(std::uint32_t path, const ActorEnvironment &environment);

  // FUN_002D73E8's other half: +0x19A names the entity itself.
  void FUN_002d73e8_rider(OriginalEntity &entity,
                          std::size_t slot,
                          const ActorEnvironment &environment);

  void FUN_00286e18_runner86(OriginalEntity &entity,
                             std::size_t slot,
                             const ActorEnvironment &environment,
                             ActorTrace &trace);

  void FUN_002875c0_bug87(OriginalEntity &entity,
                          std::size_t slot,
                          const ActorEnvironment &environment,
                          ActorTrace &trace);

  // One of DAT_00573A30's 2000 entries of 0x30.
  struct SwarmDust
  {
    std::array<float, 3> offset00{}; // +0x00, from the origin
    std::array<float, 3> origin0c{}; // +0x0C
    float phase18 = 0.0f;            // +0x18, turned but only read by kinds 0 and 2
    float rise1c = 0.0f;             // +0x1C, per frame, fixed at the spawn
    std::int16_t spread20 = 0;       // +0x20, hundredths
    std::int16_t elapsed22 = 0;      // +0x22, ticks
    std::int16_t life24 = 0;         // +0x24, ticks
    std::uint32_t colour28 = 0;      // +0x28, zero means 0xF0F0F0 on CLUT bank 1
    std::int8_t kind2c = -1;         // +0x2C, negative is free
    // What the last step drew it with, -1 for not drawn. FUN_00288590 takes it
    // from +0x22 before FUN_00288368 writes the new value back, so the fade is
    // one frame behind the clock.
    int drawnAlpha = -1;
  };

  class SwarmDustPool
  {
  public:
    static constexpr std::size_t kCount = 2000;
    static constexpr int kTextureSlot = 0x21;
    static constexpr int kDefaultClutBank = 1;
    // Packet word 0x10004580: bit 0x4000, the plain alpha blend.
    static constexpr int kBlendMode = 1;
    static constexpr int kDisplayListBucket = 0x1000;
    // 0x00325AF8, as texels on a 256-unit sheet.
    static constexpr std::array<std::array<float, 2>, 4> kTexels{{
        {0.8140624761581421f * 256.0f, 0.0015625000232830644f * 256.0f},
        {0.8140624761581421f * 256.0f, 0.02890625037252903f * 256.0f},
        {0.8414062261581421f * 256.0f, 0.02890625037252903f * 256.0f},
        {0.8414062261581421f * 256.0f, 0.0015625000232830644f * 256.0f},
    }};

    void FUN_00288330_reset();
    void FUN_00287cc0_spawn(float speed,
                            float x,
                            float z,
                            float y,
                            int count,
                            int spread,
                            std::int16_t life,
                            std::int8_t kind,
                            std::uint32_t colour,
                            std::uint32_t frameTicks,
                            const std::function<std::uint32_t()> &random);
    // The step half of FUN_00288368; the draw half is collected at publish.
    void FUN_00288368_step(std::uint32_t frameTicks, const std::function<std::uint32_t()> &random);

    // The four world corners of one entry, turned to face the camera.
    static std::array<orphen::ported::psm2::Vec3, 4>
    FUN_00288590_build_quad(const SwarmDust &dust, float cameraYaw);
    // A frame FUN_0023FD30 is not reached on submits none of it.
    void clearDraws();

    const std::array<SwarmDust, kCount> &entries() const { return entries_; }
    int DAT_00355d9c_live() const { return live_; }

  private:
    std::array<SwarmDust, kCount> entries_{};
    int live_ = 0;      // DAT_00355D9C
    bool gate_ = false; // DAT_003552D0
  };

  // One of DAT_00355D94's 1000 entries of 0x40.
  struct SwarmWake
  {
    float heading00 = 0.0f;          // +0x00: the runner's facing less a quarter turn
    float lean04 = 0.0f;             // +0x04, about y
    float pitch08 = 0.0f;            // +0x08, about x
    std::array<float, 3> offset0c{}; // +0x0C
    std::array<float, 3> origin18{}; // +0x18, where the runner was
    std::size_t owner24 = 0;         // +0x24, a pointer in the original
    float roll28 = 0.0f;             // +0x28
    std::int16_t life3a = 0;         // +0x3A, ticks; the size is this / 1000
    std::int8_t phase3c = 0;         // +0x3C: 0 free, 1 just thrown, 2 out
    // What the last step drew it at, 0 for not drawn. Taken from +0x3A before
    // the clock comes off it.
    float drawnSize = 0.0f;
  };

  class SwarmWakePool
  {
  public:
    static constexpr std::size_t kCount = 1000;
    static constexpr int kBlendMode = 2; // packet word 0x10008580: bit 0x8000
    static constexpr int kDisplayListBucket = 0x1000;
    static constexpr std::uint32_t kColour = 0x647F7F7F;
    // 0x00325A98, as fractions of the owner's own texture (+0x136).
    static constexpr std::array<std::array<float, 2>, 4> kTexcoords{{
        {0.0015625000232830644f, 0.0015625000232830644f},
        {0.0015625000232830644f, 0.5015624761581421f},
        {0.2515625059604645f, 0.5015624761581421f},
        {0.2515625059604645f, 0.0015625000232830644f},
    }};

    void FUN_002866f0_reset();
    // The only caller passes a spread and a period of 1.
    void FUN_00286678_spawn(float lean, float facing, float pitch, float roll, int frames,
                            std::size_t owner);
    void FUN_00286780_step(const EntityPool &pool,
                           std::uint32_t frameTicks,
                           const std::function<std::uint32_t()> &random);
    static std::array<orphen::ported::psm2::Vec3, 4>
    FUN_002869d8_build_quad(const SwarmWake &wake, float cameraYaw);
    void clearDraws();

    const std::array<SwarmWake, kCount> &entries() const { return entries_; }

  private:
    std::array<SwarmWake, kCount> entries_{};
  };
} // namespace orphen::ported::entity
