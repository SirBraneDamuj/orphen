#include "ported/scene/island_map.h"

#include "ported/model/psc3_skeleton.h"

#include <cmath>

namespace orphen::ported::scene
{
  namespace
  {
    // 0x00352ECC..0x00352F18, dumped from SLUS_200.11.
    constexpr float kDAT_00352ecc_elevation = 0.872664452f; // 50 degrees
    constexpr float kDAT_00352ed0_eyeDrop = 0.400000006f;
    constexpr float kDAT_00352ed4_headingDrift = 0.0174532887f;
    constexpr float kDAT_00352ed8_elevationDrift = -0.0349065773f;
    constexpr float kDAT_00352edc_driftDecay = 0.949999988f;
    constexpr float kDAT_00352ee0_right = 0.610865116f;  // 35 degrees either side of +x
    constexpr float kDAT_00352ee8_left = 2.53072691f;    // and of -x
    constexpr float kDAT_00352ef0_zoomRate = 0.00100000005f;
    constexpr float kDAT_00352ef4_verticalLow = 1.13446379f; // 65..125 degrees
    constexpr float kDAT_00352ef8_verticalHigh = 2.18166113f;
    constexpr float kDAT_00352f04_tiltRate = 0.000300000014f;
    constexpr float kDAT_00352f08_elevationMax = 0.872664452f;
    constexpr float kDAT_00352f0c_elevationMin = 0.0872664452f;
    constexpr float kDAT_00352f10_turnRate = 0.00156250002f;

    // Immediates.
    constexpr float kOpeningDistance = 4.5f;
    constexpr float kDistanceMin = 3.5f;
    constexpr float kDistanceMax = 10.0f;
    constexpr float kTickScale = 0.03125f;

    constexpr std::uint16_t kPadL1 = 0x0004;
    constexpr std::uint16_t kPadR1 = 0x0008;
  } // namespace

  const orphen::ported::psm2::ObjectPlacementRecord *FUN_002727d8_area(
      std::span<const orphen::ported::psm2::ObjectPlacementRecord> DAT_00354d70_areas, int section,
      int entry)
  {
    const std::uint32_t scene = static_cast<std::uint32_t>(section * 0x100 + entry) & 0xFFFFu;
    for (const auto &area : DAT_00354d70_areas)
    {
      const std::uint32_t first =
          static_cast<std::uint32_t>(area.angle * 0x100 + static_cast<std::int8_t>(area.param)) &
          0xFFFFu;
      const std::uint32_t count = static_cast<std::uint32_t>(static_cast<std::int32_t>(area.id)) & 0xFFFFu;
      if (scene - first < count)
      {
        return &area;
      }
    }
    return nullptr;
  }

  bool FUN_0022a418_shows_island_map(
      std::span<const orphen::ported::psm2::ObjectPlacementRecord> DAT_00354d70_areas,
      std::uint32_t DAT_003551ec_request, bool optionOn, int section, int entry,
      int previousSection, int previousEntry)
  {
    const auto *to = FUN_002727d8_area(DAT_00354d70_areas, section, entry);
    bool show = (DAT_003551ec_request & kRequestForceIslandMap) != 0;
    if (!show && section != kIslandMapSection && optionOn)
    {
      const auto *from = FUN_002727d8_area(DAT_00354d70_areas, previousSection, previousEntry);
      show = to != nullptr && from != nullptr && to != from;
    }
    return show && to != nullptr && (DAT_003551ec_request & kRequestNoIslandMap) == 0;
  }

  void IslandMap::reset()
  {
    *this = IslandMap{};
  }

  void IslandMap::open(const orphen::ported::psm2::Vec3 &marker)
  {
    DAT_00573748_lookAt_ = {0.0f, 0.0f, marker.z};
    DAT_00355d54_distance_ = kOpeningDistance;
    DAT_00355d58_heading_ = std::atan2(marker.y, marker.x);
    DAT_00355d5c_elevation_ = kDAT_00352ecc_elevation;
    DAT_00355d60_headingDrift_ = kDAT_00352ed4_headingDrift;
    DAT_00355d64_elevationDrift_ = kDAT_00352ed8_elevationDrift;
    state_ = State::Viewing;
  }

  bool IslandMap::step(const IslandMapPad &pad, std::uint32_t DAT_003555bc_frameTicks)
  {
    const float ticks = static_cast<float>(static_cast<std::int32_t>(DAT_003555bc_frameTicks));

    // The opening swing: both drifts die away over the first couple of seconds.
    DAT_00355d60_headingDrift_ *= kDAT_00352edc_driftDecay;
    DAT_00355d64_elevationDrift_ *= kDAT_00352edc_driftDecay;
    DAT_00355d58_heading_ += DAT_00355d60_headingDrift_;
    DAT_00355d5c_elevation_ += DAT_00355d64_elevationDrift_;

    // The right stick: left and right are distance, up and down elevation. The
    // clamps run only while the stick is in their sector.
    if (pad.DAT_003555f0_cameraMagnitude > 0.0f)
    {
      const float angle = pad.DAT_003555ec_cameraAngle;
      const float magnitude = pad.DAT_003555f0_cameraMagnitude;
      if ((angle > -kDAT_00352ee0_right && angle < kDAT_00352ee0_right) ||
          angle > kDAT_00352ee8_left || angle < -kDAT_00352ee8_left)
      {
        DAT_00355d54_distance_ -=
            magnitude * std::cos(angle) * kDAT_00352ef0_zoomRate * ticks * kTickScale;
        if (DAT_00355d54_distance_ > kDistanceMax)
        {
          DAT_00355d54_distance_ = kDistanceMax;
        }
        if (DAT_00355d54_distance_ < kDistanceMin)
        {
          DAT_00355d54_distance_ = kDistanceMin;
        }
      }
      if ((angle > kDAT_00352ef4_verticalLow && angle < kDAT_00352ef8_verticalHigh) ||
          (angle < -kDAT_00352ef4_verticalLow && angle > -kDAT_00352ef8_verticalHigh))
      {
        DAT_00355d5c_elevation_ +=
            magnitude * std::sin(angle) * kDAT_00352f04_tiltRate * ticks * kTickScale;
        if (DAT_00355d5c_elevation_ > kDAT_00352f08_elevationMax)
        {
          DAT_00355d5c_elevation_ = kDAT_00352f08_elevationMax;
        }
        if (DAT_00355d5c_elevation_ < kDAT_00352f0c_elevationMin)
        {
          DAT_00355d5c_elevation_ = kDAT_00352f0c_elevationMin;
        }
      }
    }

    if ((pad.uGpffffb684_held & kPadR1) != 0)
    {
      DAT_00355d58_heading_ = orphen::ported::model::FUN_00216690_wrap_angle(
          DAT_00355d58_heading_ - ticks * kDAT_00352f10_turnRate);
    }
    else if ((pad.uGpffffb684_held & kPadL1) != 0)
    {
      DAT_00355d58_heading_ = orphen::ported::model::FUN_00216690_wrap_angle(
          DAT_00355d58_heading_ + ticks * kDAT_00352f10_turnRate);
    }

    if ((pad.uGpffffb686_pressed & kIslandExitPad) != 0)
    {
      state_ = State::Leaving;
      return true;
    }
    return false;
  }

  orphen::ported::psm2::Vec3 IslandMap::eye() const
  {
    const float reach = DAT_00355d54_distance_ * std::cos(DAT_00355d5c_elevation_);
    return {reach * std::cos(DAT_00355d58_heading_) + DAT_00573748_lookAt_.x,
            reach * std::sin(DAT_00355d58_heading_) + DAT_00573748_lookAt_.y,
            DAT_00355d54_distance_ * std::sin(DAT_00355d5c_elevation_) + DAT_00573748_lookAt_.z -
                kDAT_00352ed0_eyeDrop};
  }

} // namespace orphen::ported::scene
