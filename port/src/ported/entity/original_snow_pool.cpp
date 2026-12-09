#include "ported/entity/original_snow_pool.h"

#include "ported/render/original_view_projection.h"

#include <cmath>

namespace orphen::ported::entity
{
  namespace
  {
    using orphen::ported::psm2::Vec3;
    using orphen::ported::render::Matrix4;

    // FUN_00218EB0 for one point.
    Vec3 FUN_00218eb0_transform(const Vec3 &point, const Matrix4 &matrix)
    {
      return Vec3{point.x * matrix.at(0, 0) + point.y * matrix.at(1, 0) +
                      point.z * matrix.at(2, 0) + matrix.at(3, 0),
                  point.x * matrix.at(0, 1) + point.y * matrix.at(1, 1) +
                      point.z * matrix.at(2, 1) + matrix.at(3, 1),
                  point.x * matrix.at(0, 2) + point.y * matrix.at(1, 2) +
                      point.z * matrix.at(2, 2) + matrix.at(3, 2)};
    }

    // FUN_00216868 % n with the original's `divu`. A zero divisor is `break 7`
    // on the hardware; the port answers zero, as the rain does.
    std::uint32_t modulo(std::uint32_t value, int divisor)
    {
      return divisor > 0 ? value % static_cast<std::uint32_t>(divisor) : 0u;
    }

    // FUN_0030BDB0, `__fixunssfsi`: truncate, and zero for anything not
    // positive.
    int FUN_0030bdb0_truncate(float value)
    {
      return value > 0.0f ? static_cast<int>(static_cast<std::uint32_t>(value)) : 0;
    }
  } // namespace

  void SnowParticlePool::FUN_0021b5b8_reset()
  {
    for (SnowParticle &particle : particles_)
    {
      particle = SnowParticle{};
    }
    draws_.clear();
    live_ = 0;
    DAT_00354cac_gate_ = false;
  }

  void SnowParticlePool::FUN_0021b4b8_arm(float fall, float rotateX, float rotateZ, int count,
                                          int magnitude, int height, int entityIndex)
  {
    // Every parameter and the gate first, whatever the count does.
    DAT_00354cac_gate_ = true;
    fall_ = fall;
    height_ = height;
    magnitude_ = magnitude;
    rotateX_ = rotateX;
    rotateZ_ = rotateZ;
    entityIndex_ = (entityIndex < 0 || entityIndex >= 0x100) ? -1 : entityIndex;

    if (live_ < count)
    {
      // `added < count - live` with both sides moving: halfway, as the rain.
      // The free-record scan resumes where the last one stopped and gives up
      // after 1000 busy records; the original would read past the block if it
      // ran off the end, which needs a near-full pool, and the port stops there.
      std::size_t cursor = 0;
      int added = 0;
      while (added < count - live_)
      {
        std::size_t scanned = 0;
        bool found = true;
        while (cursor < kCount && particles_[cursor].state14 >= 0)
        {
          ++cursor;
          if (++scanned > kCount - 1)
          {
            found = false;
            break;
          }
        }
        if (!found || cursor >= kCount)
        {
          return;
        }
        particles_[cursor].state14 = 0;
        ++live_;
        ++added;
      }
      return;
    }

    if (count < live_)
    {
      // Free live records from the front. `target < freed` against the
      // difference taken before the walk, so it frees one past the target.
      const int target = live_ - count;
      int freed = 0;
      for (std::size_t index = 0; index < kCount; ++index)
      {
        if (particles_[index].state14 > 0)
        {
          particles_[index].state14 = -1;
          ++freed;
          --live_;
        }
        if (target < freed)
        {
          break;
        }
      }
    }
  }

  void SnowParticlePool::FUN_0021b648_step(
      std::uint32_t frameTicks,
      const SnowCameraFrame &camera,
      const std::optional<SnowEntityAnchor> &anchor,
      const std::function<std::uint32_t()> &random,
      const std::function<float(float, float, float)> &FUN_00227798_probe)
  {
    namespace render = orphen::ported::render;

    draws_.clear();
    // 0x0021B64C / 0x0021B670: the live count must be non-zero and the gate
    // positive, or nothing is stepped.
    if (live_ == 0 || !DAT_00354cac_gate_)
    {
      return;
    }

    // FUN_00218F40 into scratchpad words 4..6.
    Vec3 origin{};
    if (anchor.has_value())
    {
      origin = Vec3{anchor->positionX20, anchor->positionY24, anchor->positionZ28};
    }
    else
    {
      const float magnitude = static_cast<float>(magnitude_);
      origin = Vec3{camera.DAT_0058c0a8_eyeX + magnitude * std::cos(camera.fGpffffb6d4_yaw),
                    camera.DAT_0058c0ac_eyeY + magnitude * std::sin(camera.fGpffffb6d4_yaw),
                    camera.DAT_0058c0b0_eyeZ};
    }

    // Word 0x7F, the floor. With an entity it is the ground under the anchor;
    // without one it is the anchor's own z. Either way the anchor takes it.
    float floor = origin.z;
    if (anchor.has_value() && FUN_00227798_probe)
    {
      floor = FUN_00227798_probe(origin.x, origin.y, origin.z);
    }
    origin.z = floor;

    // FUN_00218FE0 into word 0x68: Rx, Rz, then the anchor.
    Matrix4 poolPitch = render::FUN_0020bc38_identity();
    render::FUN_0020ba30_setRotationX(poolPitch, rotateX_);
    Matrix4 poolYaw = render::FUN_0020bc38_identity();
    render::FUN_0020bae0_setRotationZ(poolYaw, rotateZ_);
    Matrix4 poolPlace = render::FUN_0020bc38_identity();
    render::FUN_0020bb48_setTranslation(poolPlace, origin.x, origin.y, origin.z);
    Matrix4 pool = render::FUN_0020bb58_multiply(poolPitch, poolYaw);
    pool = render::FUN_0020bb58_multiply(pool, poolPlace);

    // Word 0x58: FUN_0020BB98(Rz, Rx) over the two shared .data scratch
    // matrices 0x342828 and 0x3427A8, which only ever hold those rotations over
    // an identity. Unlike the rain's, this one also takes the camera pitch, so
    // a flake faces the eye rather than standing upright.
    Matrix4 billboardYaw = render::FUN_0020bc38_identity();
    render::FUN_0020bae0_setRotationZ(billboardYaw,
                                      -camera.fGpffffb6d4_yaw - kDAT_0035232c_halfPi);
    Matrix4 billboardPitch = render::FUN_0020bc38_identity();
    render::FUN_0020ba30_setRotationX(billboardPitch, camera.fGpffffb6d8_pitch);
    const Matrix4 billboard = render::FUN_0020bb58_multiply(billboardYaw, billboardPitch);

    // Words 0x18..0x27 turned into 0x28..0x37.
    std::array<Vec3, 4> cornerOffsets{};
    for (std::size_t corner = 0; corner < 4; ++corner)
    {
      cornerOffsets[corner] = FUN_00218eb0_transform(
          Vec3{kDAT_003155b8_corners[corner][0], 0.0f, kDAT_003155b8_corners[corner][1]},
          billboard);
    }

    // Words 0x78, 0x79, 0x7A.
    const float ticks = static_cast<float>(frameTicks);
    const float fallStep = fall_ * ticks * kSnowTickScale;
    const float spinStep = ticks * kDAT_00352330_spinPerTick * kSnowTickScale;
    const float swirlStep = ticks * kDAT_00352334_swirlPerTick * kSnowTickScale;

    for (SnowParticle &particle : particles_)
    {
      if (particle.state14 < 0)
      {
        continue;
      }

      if (particle.state14 == 0)
      {
        // `frac` is rolled once and spent on both the radius and the height.
        const float angle =
            (static_cast<float>(modulo(random(), 360)) * kfGpffff83c8_twoPi) / 360.0f;
        const float frac = static_cast<float>(modulo(random(), 100)) / 100.0f;
        const float radius = frac + static_cast<float>(modulo(random(), magnitude_));
        particle.angle0c = angle;
        particle.z08 = frac + static_cast<float>(modulo(random(), height_));
        particle.x00 = radius * std::cos(angle);
        particle.y04 = radius * std::sin(angle);
        particle.state14 = 1;
        continue;
      }

      if (particle.state14 == 1)
      {
        particle.z08 -= fallStep;
        if (particle.z08 < static_cast<float>(-height_))
        {
          particle.state14 = 0;
          continue;
        }

        particle.angle0c += spinStep;
        particle.x00 += swirlStep * std::cos(particle.angle0c);
        particle.y04 += swirlStep * std::sin(particle.angle0c);

        std::array<Vec3, 4> world{};
        for (std::size_t corner = 0; corner < 4; ++corner)
        {
          world[corner] = FUN_00218eb0_transform(
              Vec3{particle.x00 + cornerOffsets[corner].x,
                   particle.y04 + cornerOffsets[corner].y,
                   particle.z08 + cornerOffsets[corner].z},
              pool);
        }

        // 0x0021BB90: the second corner against the floor.
        if (world[1].z <= floor && floor < kSnowFloorSentinel)
        {
          particle.x00 = world[1].x;
          particle.y04 = world[1].y;
          particle.z08 = floor + kfGpffff83cc_settleLift;
          particle.state14 = 2;
          particle.settleTicks10 = 0.0f;
          continue;
        }

        SnowQuad quad;
        quad.corners = world;
        quad.alpha = static_cast<int>(kSnowColour >> 24);
        draws_.push_back(quad);
        continue;
      }

      if (particle.state14 == 2)
      {
        // The timer moves before the draw, and the frame it passes 960 draws
        // nothing -- the other way round from the rain's splash.
        const float settled = particle.settleTicks10 + ticks;
        particle.settleTicks10 = settled;
        if (kSnowSettleTicks < settled)
        {
          particle.settleTicks10 = 0.0f;
          particle.state14 = 0;
          continue;
        }

        SnowQuad quad;
        for (std::size_t corner = 0; corner < 4; ++corner)
        {
          // The unturned table, its second component read as y: flat on the
          // floor.
          quad.corners[corner] = Vec3{particle.x00 + kDAT_003155b8_corners[corner][0],
                                      particle.y04 + kDAT_003155b8_corners[corner][1],
                                      particle.z08};
        }
        quad.alpha = FUN_0030bdb0_truncate(255.0f - (settled / kSnowSettleTicks) * 255.0f);
        draws_.push_back(quad);
      }
    }
  }

} // namespace orphen::ported::entity
