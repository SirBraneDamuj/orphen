#pragma once

// The soft dark blobs under characters, the last thing FUN_0020c810 draws for
// an entity.
//
//   src/FUN_0020dfb0.c  one blob per long-enough bone, thrown along a light
//   src/FUN_0020ddc8.c  submits one of those blobs
//   src/FUN_0020e558.c  the cheap version: one square under the feet
//
// Which one an entity gets is in its +0x08: 0x800 the cheap one, 4 the bone one,
// 2 the cheap one bent to the four ground heights at +0x84. None of the three
// means no shadow, and neither does an attached entity (+0x192 >= 0) cast one.

#include "ported/model/psc3_model.h"
#include "ported/model/psc3_skeleton.h"
#include "ported/psm2/psm2_runtime.h"
#include "ported/render/original_light_table.h"

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

namespace orphen::ported::entity
{
  struct OriginalEntity;
}

namespace orphen::ported::render
{
  namespace shadow
  {
    // Packet halfword 0x092A: texture slot 0x2A, CLUT bank 9.
    inline constexpr int kTextureSlot = 0x2A;
    inline constexpr int kClutBank = 9;
    // DAT_10004780's 0x4000: ordinary source-alpha blending.
    inline constexpr int kBlendMode = 1;
    // DAT_00314FF0, in the quad's corner order.
    inline constexpr float kDAT_00314ff0_uv[4][2] = {{0.50390625f, 0.37890625f},
                                                     {0.62109375f, 0.37890625f},
                                                     {0.62109375f, 0.49609375f},
                                                     {0.50390625f, 0.49609375f}};
    // 0x202020 after FUN_00207DE8 halves it, over the GS's 0x80.
    inline constexpr float kColour = 16.0f / 128.0f;
    // FUN_0020ddc8:81-89, the clamp on the display-list bucket.
    inline constexpr int kLowestBucket = 2;
    inline constexpr int kHighestBucket = 0xFFF;
  } // namespace shadow

  struct ShadowQuad
  {
    std::array<orphen::ported::psm2::Vec3, 4> corner{};
    float alpha = 0.0f;
    // The bone version sorts each blob by its own depth, the cheap one by its
    // entity's.
    bool ownDepth = true;
  };

  struct ShadowInputs
  {
    const orphen::ported::model::Psc3Model *model = nullptr;
    // 0x00357E00's bank for this entity, before the hidden bones are blanked.
    std::span<const orphen::ported::model::Matrix4> bonePalette;
    // Workspace +0x1FC: the draw opacity, 0x80 for an ordinary entity.
    std::uint8_t opacity1fc = 0x80;
    // DAT_003439C8, the scene light. It points away from the light.
    const float *DAT_003439c8_light = nullptr;
    const LightTable *DAT_00343888_lights = nullptr;
    // DAT_00355054, the letterbox: bodies with +0x02 & 7 get the bone shadow
    // while it is up.
    bool DAT_00355054_letterbox = false;
    std::function<float(float x, float y, float z)> FUN_00227798_ground;
  };

  // FUN_0020c810 from 0x0020CD04 to its end.
  void FUN_0020c810_cast_shadow(const orphen::ported::entity::OriginalEntity &entity,
                                const ShadowInputs &inputs,
                                std::vector<ShadowQuad> &out);
} // namespace orphen::ported::render
