#include "ported/entity/original_quaris_aura.h"

#include "ported/render/original_view_projection.h"

#include <cmath>

namespace orphen::ported::entity
{
  namespace
  {
    using orphen::ported::psm2::Vec3;
    using orphen::ported::render::Matrix4;

    inline constexpr float kTau = 6.283184051513672f; // 0x353fa8 / fb8 / fbc
    inline constexpr float kPi = 3.141592025756836f;  // 0x353fb0
    inline constexpr float kDAT_00353fac_boneLead = -0.20000000298023224f;
    inline constexpr float kDAT_00353fb4_spin = 0.017453288659453392f;
    inline constexpr float kDAT_00353fc0_curveInset = 0.30000001192092896f;
    inline constexpr float kDAT_00353fc4_slideInset = 0.20000000298023224f;
    inline constexpr float kDAT_00353fc8_nearCutoff = 0.699999988079071f;

    inline constexpr std::size_t kRings = QuarisAuraPool::kRingCount;
    inline constexpr std::array<std::int16_t, kRings> kDAT_003261d0_counts{
        {100, 70, 60, 60, 60, 50, 40, 40, 40, 40, 40, 40, 40}};
    inline constexpr std::array<float, kRings> kDAT_003261f0_radii{
        {1.6f, 1.4f, 1.4f, 1.2f, 1.2f, 1.0f, 1.0f, 1.0f, 0.8f, 0.8f, 0.8f, 0.8f, 0.8f}};
    inline constexpr std::array<float, kRings> kDAT_00326228_sizes{
        {1.0f, 0.8f, 0.8f, 0.8f, 0.6f, 0.6f, 0.6f, 0.6f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f}};
    // Frames, for both of the last two phases.
    inline constexpr std::array<std::int16_t, kRings> kDAT_00326260_spans{
        {5, 20, 20, 20, 20, 20, 20, 20, 20, 20, 20, 30, 30}};
    inline constexpr std::array<std::uint8_t, kRings> kDAT_00326280_banks{
        {4, 4, 5, 5, 5, 6, 6, 6, 7, 7, 7, 8, 8}};
    inline constexpr std::array<std::uint8_t, kRings> kDAT_0034f130_fromBones{
        {2, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18}};
    inline constexpr std::array<std::uint8_t, kRings> kDAT_0034f150_toBones{
        {7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19}};
    inline constexpr std::uint8_t kLooseBone = 0x17;

    // 0x326290 and 0x3262B0.
    inline constexpr float kHalfWidth = 1920.0f;
    inline constexpr float kHalfHeight = 960.0f;
    inline constexpr float kFirstU = 0.0015625000232830644f;
    inline constexpr float kFrameStepU = 0.15625f;
    inline constexpr float kFrameWidthU = 0.15234375f;
    inline constexpr float kTopV = 0.5054687261581421f;
    inline constexpr float kBottomV = 0.6539062261581421f;

    inline constexpr std::uint32_t kGrey = 0xF0F0F0u;

    // 0x00314FB0 / 0x00314FC0: FUN_0020B600's screen test, in GS units.
    inline constexpr std::int32_t kScreenLeft = 27648;
    inline constexpr std::int32_t kScreenRight = 37888;
    inline constexpr std::int32_t kScreenTop = 30976;
    inline constexpr std::int32_t kScreenBottom = 34560;

    Vec3 transform(const Vec3 &point, const Matrix4 &matrix)
    {
      return {point.x * matrix.at(0, 0) + point.y * matrix.at(1, 0) + point.z * matrix.at(2, 0) +
                  matrix.at(3, 0),
              point.x * matrix.at(0, 1) + point.y * matrix.at(1, 1) + point.z * matrix.at(2, 1) +
                  matrix.at(3, 1),
              point.x * matrix.at(0, 2) + point.y * matrix.at(1, 2) + point.z * matrix.at(2, 2) +
                  matrix.at(3, 2)};
    }

    // FUN_0023A990: a quadratic Bezier.
    float bezier(float t, float a, float b, float c)
    {
      const float left = 1.0f - t;
      return left * left * a + (left + left) * t * b + t * t * c;
    }

    // `(float)level << 24`, wrapping: a full span is 0x100 and comes out as 0.
    std::uint32_t alphaByte(std::int32_t level)
    {
      return (static_cast<std::uint32_t>(level) << 24) | kGrey;
    }

    // `(short)(timer - ticks)`, stored, and whether it went negative.
    bool expired(std::int16_t &timer, std::uint32_t ticks)
    {
      timer = static_cast<std::int16_t>(static_cast<std::uint16_t>(timer) -
                                        static_cast<std::uint16_t>(ticks));
      return timer < 0;
    }
  } // namespace

  void QuarisAuraPool::reset()
  {
    particles_.fill(Particle{});
    draws_.clear();
  }

  void QuarisAuraPool::claim(int count, std::int8_t ring,
                             const std::function<std::uint32_t()> &random)
  {
    for (int made = 0; made < count; ++made)
    {
      for (Particle &particle : particles_)
      {
        if (particle.state60 >= 0)
        {
          continue;
        }
        particle.state60 = 0;
        particle.position00 = Vec3{};
        particle.ring61 = ring;
        particle.angle30 = (static_cast<float>(random() % 360u) * kTau) / 360.0f;
        break;
      }
    }
  }

  void QuarisAuraPool::FUN_002b3c50_fill(const std::function<std::uint32_t()> &random)
  {
    reset();
    if (!random)
    {
      return;
    }
    for (std::size_t ring = 0; ring < kRings; ++ring)
    {
      claim(kDAT_003261d0_counts[ring], static_cast<std::int8_t>(ring), random);
    }
    claim(100, -1, random);
  }

  void QuarisAuraPool::FUN_002b4130_step(std::size_t bossSlot, const ActorEnvironment &environment)
  {
    namespace render = orphen::ported::render;
    draws_.clear();
    if (!environment.FUN_0020dc88_bone_point || !environment.random)
    {
      return;
    }
    const std::uint32_t ticks = environment.frameTicks;
    const auto percent = [&environment](std::uint32_t range)
    { return static_cast<float>(environment.random() % range) / 100.0f; };

    // FUN_002B3E78. Each ring's own down is the line between its two bones.
    std::array<Matrix4, kRings> frames{};
    for (std::size_t ring = 0; ring < kRings; ++ring)
    {
      const Vec3 from = environment.FUN_0020dc88_bone_point(bossSlot, kDAT_0034f130_fromBones[ring],
                                                            Vec3{0.0f, kDAT_00353fac_boneLead, 0.0f});
      const Vec3 to =
          environment.FUN_0020dc88_bone_point(bossSlot, kDAT_0034f150_toBones[ring], Vec3{});
      const float dx = from.x - to.x;
      const float dy = from.y - to.y;
      const float pitch = std::atan2(std::sqrt(dx * dx + dy * dy), from.z - to.z);
      const float yaw = std::atan2(dy, dx);
      Matrix4 tip = render::FUN_0020bc38_identity();
      render::FUN_0020ba88_setRotationY(tip, pitch);
      Matrix4 turn = render::FUN_0020bc38_identity();
      render::FUN_0020bae0_setRotationZ(turn, kPi - yaw);
      Matrix4 place = render::FUN_0020bc38_identity();
      render::FUN_0020bb48_setTranslation(place, from.x, from.y, from.z);
      frames[ring] = render::FUN_0020bb58_multiply(render::FUN_0020bb58_multiply(tip, turn), place);
    }
    const Vec3 tail = environment.FUN_0020dc88_bone_point(bossSlot, kLooseBone, Vec3{});

    // FUN_002B4878.
    const auto draw = [this, &environment](Particle &particle, const Matrix4 *frame,
                                           std::uint32_t colour, std::uint8_t bank)
    {
      particle.world10 =
          frame != nullptr ? transform(particle.position00, *frame) : particle.position00;
      ActorEnvironment::ProjectedPoint at;
      if (!environment.FUN_0020b600_project ||
          !environment.FUN_0020b600_project(particle.world10, at) || at.gsX < kScreenLeft ||
          at.gsX > kScreenRight || at.gsY < kScreenTop || at.gsY > kScreenBottom ||
          1.0f / at.viewZ > kDAT_00353fc8_nearCutoff)
      {
        return;
      }
      draws_.push_back(QuarisAuraDraw{particle.world10, particle.size58, colour, bank,
                                      static_cast<std::uint8_t>(environment.random() % 6u)});
    };

    for (Particle &particle : particles_)
    {
      const auto ring = static_cast<std::size_t>(particle.ring61 < 0 ? 0 : particle.ring61);
      switch (particle.state60)
      {
      case 0:
        particle.angle30 = (static_cast<float>(environment.random() % 360u) * kTau) / 360.0f;
        if (particle.ring61 < 0)
        {
          const float reach = percent(100u);
          const float angle =
              (static_cast<float>((environment.random() % 36u) * 10u) * kTau) / 360.0f;
          particle.position00 = Vec3{tail.x + reach * std::cos(angle),
                                     tail.y + reach * std::sin(angle), tail.z - reach};
          particle.size58 = kDAT_00326228_sizes.back() + percent(20u);
          particle.span5e = static_cast<std::int16_t>((environment.random() % 100u + 50u) * 32u);
          particle.timer5c = particle.span5e;
          particle.state60 = 3;
        }
        else
        {
          const float rim = kDAT_003261f0_radii[ring];
          const float inset = rim - kDAT_00353fc0_curveInset;
          const float cosine = std::cos(particle.angle30);
          const float sine = std::sin(particle.angle30);
          particle.curve34[0] = Vec3{};
          particle.curve34[1] = Vec3{rim * cosine, rim * sine, 0.0f};
          particle.curve34[2] = Vec3{inset * cosine, inset * sine, -2.0f};
          particle.position00 = Vec3{};
          particle.span5e = static_cast<std::int16_t>((environment.random() % 30u + 70u) * 32u);
          particle.timer5c = particle.span5e;
          particle.size58 = kDAT_00326228_sizes[ring] + percent(20u);
          particle.state60 = 1;
        }
        break;

      case 1:
      {
        const float t = static_cast<float>(particle.span5e - particle.timer5c) /
                        static_cast<float>(particle.span5e);
        const auto &curve = particle.curve34;
        particle.position00 = Vec3{bezier(t, curve[0].x, curve[1].x, curve[2].x),
                                   bezier(t, curve[0].y, curve[1].y, curve[2].y),
                                   bezier(t, curve[0].z, curve[1].z, curve[2].z)};
        draw(particle, &frames[ring], 0xF0F0F0F0u, kDAT_00326280_banks[ring]);
        if (expired(particle.timer5c, ticks))
        {
          particle.state60 = 2;
          particle.span5e = static_cast<std::int16_t>(kDAT_00326260_spans[ring] << 5);
          particle.timer5c = particle.span5e;
        }
        break;
      }

      case 2:
      {
        const float inset = kDAT_003261f0_radii[ring] - kDAT_00353fc4_slideInset;
        particle.position00.x = inset * std::cos(particle.angle30);
        particle.position00.y = inset * std::sin(particle.angle30);
        particle.position00.z -= (static_cast<float>(ticks) * 80.0f) / 32000.0f;
        particle.angle30 += kDAT_00353fb4_spin * static_cast<float>(ticks) * 0.03125f;
        const auto level = static_cast<std::int32_t>(
            (static_cast<float>(particle.timer5c) / static_cast<float>(particle.span5e)) * 128.0f);
        draw(particle, &frames[ring], alphaByte(level + 0x80), kDAT_00326280_banks[ring]);
        if (expired(particle.timer5c, ticks))
        {
          particle.state60 = 3;
          particle.position00 = particle.world10;
          particle.span5e = static_cast<std::int16_t>(kDAT_00326260_spans[ring] << 5);
          particle.timer5c = particle.span5e;
        }
        break;
      }

      case 3:
      {
        const auto level = static_cast<std::int32_t>(
            (static_cast<float>(particle.timer5c) / static_cast<float>(particle.span5e)) * 256.0f);
        draw(particle, nullptr, alphaByte(level), kDAT_00326280_banks[0]);
        if (expired(particle.timer5c, ticks))
        {
          particle.state60 = 0;
        }
        break;
      }

      default:
        break;
      }
    }
  }

  orphen::ported::render::SpriteQuad
  QuarisAuraPool::FUN_002b4878_build_quad(const QuarisAuraDraw &draw,
                                          std::int32_t gsOriginX, std::int32_t gsOriginY,
                                          float viewZ,
                                          float projectionScaleX, float projectionScaleY,
                                          float screenCentreX, float screenCentreY,
                                          float textureWidth, float textureHeight)
  {
    orphen::ported::render::SpriteQuad quad;
    const auto reachX = static_cast<std::int32_t>(kHalfWidth * draw.size / viewZ);
    const auto reachY = static_cast<std::int32_t>(kHalfHeight * draw.size / viewZ);
    const float perX = viewZ / projectionScaleX;
    const float perY = viewZ / projectionScaleY;
    quad.x0 = (static_cast<float>(gsOriginX - reachX) - screenCentreX) * perX;
    quad.x1 = (static_cast<float>(gsOriginX + reachX) - screenCentreX) * perX;
    quad.y0 = (static_cast<float>(gsOriginY - reachY) - screenCentreY) * perY;
    quad.y1 = (static_cast<float>(gsOriginY + reachY) - screenCentreY) * perY;
    quad.viewZ = viewZ;

    const float left = kFirstU + kFrameStepU * static_cast<float>(draw.frame);
    quad.u0 = left * textureWidth;
    quad.u1 = (left + kFrameWidthU) * textureWidth;
    quad.v0 = kTopV * textureHeight;
    quad.v1 = kBottomV * textureHeight;

    for (int channel = 0; channel < 4; ++channel)
    {
      quad.colour[channel] =
          static_cast<float>(((draw.colour >> (channel * 8)) & 0xFEu) >> 1) / 128.0f;
    }
    quad.blendMode = 1; // 0x10004580
    quad.displayListBucket = 0x1000;
    return quad;
  }
} // namespace orphen::ported::entity
