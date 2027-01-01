#pragma once

// The cloud round the s14_e027 boss while its shield is up: a thousand sprites,
// most of them running down the egg's bones and a hundred hanging at its tail.
//
//   src/FUN_002b3c50.c   carve the pool, 680 entries over thirteen bone rings
//                        (0x003261D0) and 100 loose ones
//   src/FUN_002b3d58.c   claim entries for one ring
//   src/FUN_002b3e78.c   the thirteen frames, each from a bone toward the next
//   src/FUN_002b4130.c   step and draw
//   src/FUN_002b4878.c   one sprite
//
// A ring entry goes 1 (a curve from the bone out to the ring's rim), 2 (sliding
// down the next bone, turning), 3 (fading where it stopped), and round again
// from 0. A loose one is only ever 0 and 3.
//
// The step rolls the random number generator, once more for every sprite that
// lands on screen, which is why the projection test is here and not in the draw.

#include "ported/entity/actor_frame_update.h"
#include "ported/psm2/psm2_runtime.h"
#include "ported/render/original_sprite_pass.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace orphen::ported::entity
{
  struct QuarisAuraDraw
  {
    orphen::ported::psm2::Vec3 position{};
    float size = 0.0f;
    std::uint32_t colour = 0;
    std::uint8_t clutBank = 0;
    std::uint8_t frame = 0;
  };

  class QuarisAuraPool
  {
  public:
    static constexpr std::size_t kCount = 1000;
    static constexpr std::size_t kRingCount = 13;
    // The sheet is type 0x190's own texture (FUN_002B3C50 spawns one to read
    // its +0x136 and frees it).
    static constexpr std::int32_t kTextureType = 0x190;

    void reset();
    void clearDraws() { draws_.clear(); }

    void FUN_002b3c50_fill(const std::function<std::uint32_t()> &random);
    void FUN_002b4130_step(std::size_t bossSlot, const ActorEnvironment &environment);

    const std::vector<QuarisAuraDraw> &drawList() const { return draws_; }

    // FUN_002B4878's packet, at a point already projected to GS units. The
    // caller fills in the texture slot and scales the texture coordinates.
    static orphen::ported::render::SpriteQuad
    FUN_002b4878_build_quad(const QuarisAuraDraw &draw,
                            std::int32_t gsOriginX, std::int32_t gsOriginY,
                            float viewZ,
                            float projectionScaleX, float projectionScaleY,
                            float screenCentreX, float screenCentreY,
                            float textureWidth, float textureHeight);

  private:
    struct Particle
    {
      orphen::ported::psm2::Vec3 position00{};
      orphen::ported::psm2::Vec3 world10{};
      float angle30 = 0.0f;
      std::array<orphen::ported::psm2::Vec3, 3> curve34{};
      float size58 = 0.0f;
      std::int16_t timer5c = 0;
      std::int16_t span5e = 0;
      std::int8_t state60 = -1;
      std::int8_t ring61 = 0;
    };

    void claim(int count, std::int8_t ring, const std::function<std::uint32_t()> &random);

    std::array<Particle, kCount> particles_{};
    std::vector<QuarisAuraDraw> draws_;
  };
} // namespace orphen::ported::entity
