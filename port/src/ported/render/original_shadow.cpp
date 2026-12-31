#include "ported/render/original_shadow.h"

#include "ported/entity/original_entity.h"

#include <cmath>
#include <cstddef>

namespace orphen::ported::render
{
  namespace
  {
    using Vec3 = orphen::ported::psm2::Vec3;

    inline constexpr float kNoGround = -1000.0f;
    // gp-0x7F00 .. gp-0x7EF0.
    inline constexpr float kDAT_00352070_steepestLight = -0.20000000298023224f;
    inline constexpr float kDAT_00352074_nearestLight = 0.20000000298023224f;
    inline constexpr float kDAT_00352078_lift = 0.019999999552965164f;
    inline constexpr float kDAT_0035207c_boneLengthScale = 1365.3333740234375f;
    inline constexpr float kDAT_00352080_shortestBone = 0.05000000074505806f;
    // 0x00352084 and 0x00352088, FUN_0020e558's pair.
    inline constexpr float kDAT_00352084_ledge = 0.30000001192092896f;
    inline constexpr float kDAT_00352088_lift = 0.019999999552965164f;

    // FUN_00207DE8's fold on a textured packet's alpha byte.
    float packetAlpha(int alpha)
    {
      return static_cast<float>((alpha & 0xFE) >> 1) / 128.0f;
    }

    // FUN_0020ddc8's corners: flat, however the ground slopes.
    void FUN_0020ddc8_blob(const Vec3 &at, float radius, int alpha, std::vector<ShadowQuad> &out)
    {
      ShadowQuad quad;
      quad.corner = {Vec3{at.x - radius, at.y - radius, at.z}, Vec3{at.x + radius, at.y - radius, at.z},
                     Vec3{at.x + radius, at.y + radius, at.z}, Vec3{at.x - radius, at.y + radius, at.z}};
      quad.alpha = packetAlpha(alpha);
      out.push_back(quad);
    }

    // FUN_0020dfb0's body for one light: the direction it shines in, and how
    // strong its shadow is.
    void castFromLight(const orphen::ported::entity::OriginalEntity &entity,
                       const ShadowInputs &inputs,
                       const std::vector<Vec3> &bones,
                       const Vec3 &light,
                       int strength,
                       std::vector<ShadowQuad> &out)
    {
      const float standing = entity.positionY28;
      std::vector<Vec3> landed(bones.size());
      for (std::size_t bone = 0; bone < bones.size(); ++bone)
      {
        const Vec3 &from = bones[bone];
        Vec3 &at = landed[bone];
        at.z = kNoGround;
        if (from.z == kNoGround)
        {
          continue;
        }
        const float along = (standing - from.z) / light.z;
        at.x = light.x * along + from.x;
        at.y = light.y * along + from.y;
        // A light level with the feet divides by zero. The EE's FPU gives a huge
        // number and the ground query then finds nothing.
        if (!std::isfinite(at.x) || !std::isfinite(at.y))
        {
          continue;
        }
        const float ground = inputs.FUN_00227798_ground(at.x, at.y, standing) + kDAT_00352078_lift;
        if (from.z < ground)
        {
          at.z = ground - from.z > 2.0f ? kNoGround : from.z;
        }
        else
        {
          at.z = ground < standing - 1.0f ? kNoGround : ground;
        }
      }

      const auto &submeshes = inputs.model->submeshes;
      for (std::size_t bone = 0; bone < landed.size(); ++bone)
      {
        const float radius =
            static_cast<float>(static_cast<std::int16_t>(submeshes[bone].byteLength)) /
            kDAT_0035207c_boneLengthScale;
        // The low byte of +0x0A, signed. A root carries junk in it, but a root is
        // the last bone, and that one is never cast.
        const auto parent = static_cast<std::int8_t>(submeshes[bone].field0a & 0xFFu);
        if (radius < kDAT_00352080_shortestBone || landed[bone].z == kNoGround || parent < 0 ||
            static_cast<std::size_t>(parent) >= landed.size() ||
            landed[static_cast<std::size_t>(parent)].z == kNoGround)
        {
          continue;
        }
        const Vec3 &from = landed[bone];
        const Vec3 &to = landed[static_cast<std::size_t>(parent)];
        // The higher the bone, the fainter: gone at 1.5 units.
        int alpha = 0x100 - static_cast<int>((bones[bone].z - from.z) * 170.0f);
        if (alpha < 1)
        {
          continue;
        }
        alpha = ((alpha < 0x100 ? alpha : 0xFF) * strength) / 0x100;

        const float dx = from.x - to.x;
        const float dy = from.y - to.y;
        const float dz = from.z - to.z;
        const float length = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (length < radius)
        {
          FUN_0020ddc8_blob(from, radius, alpha, out);
          continue;
        }
        const int count = static_cast<int>(length / (radius / 1.5f)) + 1;
        for (int step = 0; step < count; ++step)
        {
          const float t = static_cast<float>(step) / static_cast<float>(count);
          FUN_0020ddc8_blob({from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t,
                             from.z + (to.z - from.z) * t},
                            radius, alpha, out);
        }
      }
    }

    void FUN_0020dfb0_bone_shadow(const orphen::ported::entity::OriginalEntity &entity,
                                  const ShadowInputs &inputs,
                                  std::vector<ShadowQuad> &out)
    {
      if (inputs.model == nullptr || !inputs.FUN_00227798_ground ||
          inputs.bonePalette.size() < inputs.model->submeshes.size())
      {
        return;
      }
      std::vector<Vec3> bones(inputs.model->submeshes.size());
      for (std::size_t bone = 0; bone < bones.size(); ++bone)
      {
        const auto &matrix = inputs.bonePalette[bone];
        bones[bone] = {matrix[12], matrix[13], matrix[14]};
      }
      if (!bones.empty())
      {
        bones.back().z = kNoGround;
      }

      for (std::uint32_t index = 0;
           inputs.DAT_00343888_lights != nullptr && index < LightTable::kSlotCount; ++index)
      {
        const auto &lamp = inputs.DAT_00343888_lights->slot(index);
        if (lamp.radius == 0.0f)
        {
          continue;
        }
        const Vec3 away{entity.positionX20 - lamp.x, entity.positionZ24 - lamp.y,
                        entity.positionY28 - lamp.z};
        const float distance = std::sqrt(away.x * away.x + away.y * away.y + away.z * away.z);
        if (distance < kDAT_00352074_nearestLight)
        {
          continue;
        }
        const int near = static_cast<int>(((3.0f - distance) / 3.0f) * 256.0f);
        if (near < 10)
        {
          continue;
        }
        castFromLight(entity, inputs, bones, away,
                      (inputs.opacity1fc * (near < 0x100 ? near : 0xFF)) / 0x400, out);
      }

      // The scene's own light, straight down if it is close to level.
      const float *scene = inputs.DAT_003439c8_light;
      const Vec3 light = scene == nullptr || kDAT_00352070_steepestLight < scene[2]
                             ? Vec3{0.0f, 0.0f, -1.0f}
                             : Vec3{scene[0], scene[1], scene[2]};
      castFromLight(entity, inputs, bones, light, inputs.opacity1fc >> 2, out);
    }

    void FUN_0020e558_square_shadow(const orphen::ported::entity::OriginalEntity &entity,
                                    const ShadowInputs &inputs,
                                    bool followCorners,
                                    std::vector<ShadowQuad> &out)
    {
      const float ground = entity.groundHeight4c;
      const float corners[4] = {entity.cornerHeight84, entity.cornerHeight88, entity.cornerHeight8c,
                                entity.cornerHeight90};
      float height[4];
      int overLedge = 0;
      for (int corner = 0; corner < 4; ++corner)
      {
        height[corner] = ground;
        if (followCorners)
        {
          if (corners[corner] < ground - kDAT_00352084_ledge)
          {
            ++overLedge;
          }
          else
          {
            height[corner] = corners[corner];
          }
        }
        height[corner] += kDAT_00352088_lift;
      }
      if (overLedge >= 2)
      {
        return;
      }
      const float x = entity.positionX20;
      const float y = entity.positionZ24;
      const float r = entity.radius54;
      ShadowQuad quad;
      quad.corner = {Vec3{x - r, y - r, height[0]}, Vec3{x + r, y - r, height[1]},
                     Vec3{x + r, y + r, height[2]}, Vec3{x - r, y + r, height[3]}};
      quad.alpha = packetAlpha(inputs.opacity1fc);
      quad.ownDepth = false;
      out.push_back(quad);
    }
  } // namespace

  void FUN_0020c810_cast_shadow(const orphen::ported::entity::OriginalEntity &entity,
                                const ShadowInputs &inputs,
                                std::vector<ShadowQuad> &out)
  {
    const std::uint16_t flags = entity.halfword08;
    if (inputs.opacity1fc == 0 || inputs.opacity1fc == 3 || (flags & 0x806u) == 0 ||
        entity.parentSlot192 >= 0)
    {
      return;
    }
    if ((flags & 0x800u) != 0)
    {
      FUN_0020e558_square_shadow(entity, inputs, false, out);
      return;
    }
    if ((inputs.DAT_00355054_letterbox && (entity.descriptorFlags02 & 7u) != 0) || (flags & 4u) != 0)
    {
      FUN_0020dfb0_bone_shadow(entity, inputs, out);
      return;
    }
    FUN_0020e558_square_shadow(entity, inputs, (entity.halfword04 & 2u) == 0, out);
  }
} // namespace orphen::ported::render
