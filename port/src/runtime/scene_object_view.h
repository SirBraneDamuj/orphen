#pragma once

#include "ported/model/psc3_model.h"
#include "ported/model/psc3_skeleton.h"
#include "ported/psm2/psm2_runtime.h"
#include "ported/psm2/psm2_uv_animation.h"

#include <array>
#include <cstdint>
#include <vector>

namespace orphen::port
{

  // A script-spawned entity, flattened for rendering. Built from the entity pool
  // each time the scene reloads, the same way PlayerViewState is built from the
  // lead player.
  //
  // Each draws as its PSC3 model when one resolved, and always as a labelled
  // debug box sized from the type descriptor's collision radius and height --
  // the box is deliberately kept, not a fallback.
  struct SceneObjectView
  {
    std::size_t slot = 0;
    std::int32_t typeId = 0;
    std::int32_t modelIndex = -1; // -1 when the descriptor was not resolvable
    orphen::ported::psm2::Vec3 position{};
    // Where the entity actually *is*. Normally the same as `position`, but an
    // entity attached to another's bone (+0x192) keeps a bone-local offset in
    // +0x20..+0x28, so its world origin is the translation of the root matrix
    // FUN_0020cdc0 built from the bone. FUN_0020c810's attached branch copies
    // the parent's screen position into the child for exactly this reason: the
    // depth sort and the debug box both need a world point, and the entity's own
    // position fields are not one.
    orphen::ported::psm2::Vec3 worldOrigin{};
    float facingRadians = 0.0f;
    float radius = 0.0f;
    float height = 0.0f;
    float groundHeight = 0.0f;
    bool descriptorResolved = false;
    // Entity +0x134. FUN_0020c810:140 copies it into the draw header and
    // substitutes 0x80 when it is zero, so this is an alpha on the GS's
    // 0x80 = x1.0 scale and **zero means fully opaque**, not invisible. The
    // chest cutscene's cross-fade is the only thing that drives it so far.
    std::uint8_t fadeLevel = 0;
    // FUN_0020c810:0x0020CCE8. A draw alpha of exactly 3 returns after the pose
    // is built and the drawn latch raised, but before the model (FUN_0020eec0),
    // the motion trails (FUN_0020e840) and the shadows. So 3 is the scripts'
    // "posed but invisible", not 3/128 opaque: s03_e006 parks the whole party
    // on it until the warp. The original tests 0 too, but only its distance
    // fade can produce that, and the port does not model it.
    bool submitted() const { return fadeLevel != 3; }
    // Entity +0x138, the additive tint. FUN_0020eec0:53-61 adds its low three
    // bytes -- R, G, B in that order -- onto the byte triple VU0 just wrote to
    // the draw context at ctx+0x1BC, clamping each at 255, which is the same
    // register the dynamic point lights sum into. It is how every enemy in the
    // game flashes when it is hit: the mast boss and the crab both hold
    // 0x14C8 (R+200, G+20) for the length of their hit timer.
    std::uint32_t fadeColor138 = 0;
    // Entity +0x133. FUN_0020c810:216 scales it by fGpffff80c4 into the draw
    // context's ctx+0x140, and FUN_0020eec0:181 adds that to the view depth
    // before keying the sort bucket -- so a negative byte pulls the whole model
    // in front of things it is geometrically level with. Effects that wrap the
    // caster live on it: the three shield barriers set -10, the summon veil
    // -48 with +48 on the caster, the ground rings and markers -12.
    std::int8_t depthBias133 = 0;
    // Entity +0x08 bit 0x40. FUN_0020EEC0:181 skips the depth key altogether
    // and links the model into sort bucket 0x1005 -- past the whole depth
    // table and among the 2D overlays, over the Equip screen's bars (0x1004)
    // and under its button glyphs. The Equip screen's slot icons are the
    // entities that carry it.
    bool overlayBucket08_40 = false;

    // Null when the type has no static descriptor (the map-streamed ids from
    // 0x272) or the grp record is not in any open bundle.
    const orphen::ported::model::Psc3Model *model = nullptr;
    // Slot in the texture cache, or kNoTextureSlot.
    int textureSlot = -1;
    // Entity +0xAC, the pose column every bone's track is indexed by.
    std::uint16_t poseColumn = 0;
    // One world matrix per submesh, already through FUN_0020d188's filter.
    //
    // This is built during the simulation step rather than at draw time, which
    // it has to be: the filter carries state from frame to frame, so building
    // it from render() would advance the animation once per drawn frame instead
    // of once per simulation frame, and not at all when running headless. The
    // original builds it in FUN_0020c5a8, inside the frame function, for the
    // same reason. Empty when the entity has no model.
    std::vector<orphen::ported::model::Matrix4> bonePalette;
    // Entity +0x168 reduced to the bones whose byte is negative -- the ones
    // FUN_0020eec0 uploads as a zero matrix. Empty when nothing is hidden.
    //
    // The palette above already carries the zero matrix for these, which is
    // faithful, but a zero matrix is not how the *hardware* makes them vanish.
    // On VU1 the transformed vertex comes out with w = 0 and the perspective
    // divide sends it to a float with no finite screen position, so the GS
    // never sees a primitive worth clipping. In a rasteriser with a real
    // divide, the same vertices land on the world origin instead and any
    // primitive with one corner on a hidden bone and another on a visible one
    // stretches from the character to that point -- which is what the pink
    // streak off Sephy's hair and the flesh-coloured spike out of Orphen's neck
    // were. Skipping the primitive is the closest thing a finite rasteriser has
    // to a vertex with no position.
    std::vector<std::uint8_t> hiddenBones;
    bool boneHidden(std::uint8_t bone) const
    {
      return bone < hiddenBones.size() && hiddenBones[bone] != 0;
    }
    // One hidden corner is enough to lose the primitive, from every pass that
    // draws it. The caller has already range-checked the vertex indices.
    bool touchesHiddenBone(const orphen::ported::model::Psc3Model &drawn,
                           const orphen::ported::model::Psc3Primitive &primitive) const
    {
      if (hiddenBones.empty())
      {
        return false;
      }
      for (std::size_t corner = 0; corner < primitive.cornerCount(); ++corner)
      {
        if (boneHidden(drawn.vertices[primitive.vertexIndices[corner]].boneIndex))
        {
          return true;
        }
      }
      return false;
    }
    // The rest of what FUN_0020cdc0 builds the root matrix from: +0x14C scales
    // x and y, +0x150 scales z, and +0x154 / +0x158 are pitch and roll on top
    // of the facing in +0x5C. All of them are 1/1/0/0 for every entity in
    // s01_e024, but the root matrix is theirs, not the facing's alone.
    float scale = 1.0f;      // +0x14C
    float scaleZ150 = 1.0f;  // +0x150
    float rotationX154 = 0.0f;
    float rotationY158 = 0.0f;

    // FUN_0020EEC0's 0x640702B0 upload: the seven (u, v) pairs VU1 adds to the
    // baked texture coordinates, already normalised to the 0..1 the port's UVs
    // use. Index n is what a subdraw's texture bank n + 1 selects; bank 0 does
    // not animate. Stepped once per drawn entity in attachModel, because
    // FUN_0020C810 steps the entity's own copy of the script on the way to
    // building this, and the state has to advance once per simulation frame
    // rather than once per rendered one.
    std::array<orphen::ported::psm2::UvOffset,
               orphen::ported::psm2::kUvAnimationUploadSlots> uvAnimationOffsets{};

    // False for the lead player, which draws its own magenta box and ground
    // triangle through drawLeadPlayer. It is in this list only so its model
    // gets drawn with everything else.
    bool drawDebugBox = true;

    // Set on the lead only: what an attack's boxes are tested against, for the
    // debug view. Offset +0x110, radius +0x11C, height +0x120, and +0x04 bit
    // 0x10, which takes it out of the hit tests.
    std::array<float, 3> hurtOffset110{};
    float hurtRadius11c = 0.0f;
    float hurtHeight120 = 0.0f;
    bool unhittable04_10 = false;
  };

  using SceneObjectViewList = std::vector<SceneObjectView>;

} // namespace orphen::port
