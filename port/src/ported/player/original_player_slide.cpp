// Slipping: the two passes FUN_00251ED8 runs around the state dispatch that
// move the lead without the pad's say-so.
//
//   src/FUN_00252658.c   before the dispatch: sliding down a face steeper than
//                        the entity's own walkable limit, +0x80
//   src/FUN_00253080.c   after it: momentum on ice -- a surface of class 0xD --
//                        and the carry of that momentum through the air
//
// Both *assign* +0x30 / +0x34, where walking adds to them. On ice that is the
// whole effect: the state handler has just written an ordinary run step, and
// FUN_00253080 throws it away and writes its own velocity over it.

#include "ported/player/original_player_controller.h"

#include "ported/psm2/psm2_runtime.h"

#include <cmath>
#include <cstdint>

namespace orphen::ported::player
{
  namespace
  {
    // DAT_0031E188..DAT_0031E19C, seeded by FUN_00251CD0. The block is zeros in
    // the executable; these are FUN_00251CD0's values, read back from a running
    // game.
    constexpr float kDAT_0031e188_push = 8.0f;
    constexpr float kDAT_0031e18c_downhill = 0.0799999982f;
    constexpr float kDAT_0031e198_drag = 0.0149999997f;
    constexpr float kDAT_0031e19c_friction = 0.00100000005f;

    constexpr float kDAT_00352870_minimumPull = 0.00100000005f;
    constexpr float kDAT_00352874_minimumSpeed = 0.00100000005f;

    constexpr std::uint32_t kTerrainClassMask = 0xF0000000u;
    constexpr std::uint32_t kTerrainClassIce = 0xD0000000u;

    // FUN_00253080's `+0x0C & 0x262`: last frame's move was refused (0x2),
    // clamped against an entity (0x20, 0x40) or failed +0x78 (0x200).
    constexpr std::uint32_t kPhysicsBlocked0c = 0x0262u;

    constexpr float kDAT_0035284c_sidestep = 0.785398006f; // pi / 4
    constexpr float kDAT_00352850_sidestep = 0.785398006f;
    constexpr float kDAT_00352854_press = 0.0799999982f;
    constexpr std::uint8_t kSlideLimit = 0x1F;
    constexpr std::uint8_t kSlideStuck = 0x1D;
  } // namespace

  void OriginalPlayerController::FUN_00251cd0_reset_slide()
  {
    DAT_0031e190_driftX_ = 0.0f;
    DAT_0031e194_driftZ_ = 0.0f;
  }

  void OriginalPlayerController::FUN_00252658_update_slope_slide()
  {
    auto &lead = entity();
    const bool grounded = (lead.collisionFlags0c & 1u) != 0;
    if ((lead.slopeSlide1ba == 0 && !grounded) || lead.groundPrimitive0a < 0 || movingFloorMap_ == nullptr)
    {
      lead.slopeSlide1ba = 0;
      return;
    }

    const auto packed = static_cast<std::uint16_t>(lead.groundPrimitive0a);
    const std::size_t primitive = packed & 0x3FFFu;
    const std::size_t half = packed >> 14;
    const auto &records = movingFloorMap_->DAT_003556b0_dRecords78;
    if (primitive >= records.size() || half > 1 || !(lead.slopeLimit80 < records[primitive].slopeAngle[half]))
    {
      lead.slopeSlide1ba = 0;
      return;
    }

    // The face's unit normal, whose x and y point downhill.
    float pushX = records[primitive].unitNormal[half].x;
    float pushZ = records[primitive].unitNormal[half].y;
    lead.desiredDeltaX30 = 0.0f;
    lead.desiredDeltaZ34 = 0.0f;
    if (lead.slopeSlide1ba == 0)
    {
      lead.slopeSlide1ba = 1;
    }
    else if (lead.slopeSlideHeight1a0 == lead.positionY28)
    {
      // No lower than last frame, so something is in the way: shove 45 degrees
      // to one side and then the other, four times as hard.
      float heading = std::atan2(pushZ, pushX);
      if (DAT_003555b4_frameCounter_ != nullptr && (*DAT_003555b4_frameCounter_ & 1u) != 0)
      {
        heading += kDAT_0035284c_sidestep;
      }
      else
      {
        heading -= kDAT_00352850_sidestep;
      }
      pushX = std::cos(heading) * 4.0f;
      pushZ = std::sin(heading) * 4.0f;
      ++DAT_00355004_slideStuckFrames_;
    }
    else
    {
      DAT_00355004_slideStuckFrames_ = 0;
    }

    lead.slopeSlideHeight1a0 = lead.positionY28;
    lead.desiredDeltaX30 += pushX * 0.015625f;
    lead.desiredDeltaZ34 += pushZ * 0.015625f;
    lead.desiredDeltaY38 -= kDAT_00352854_press;

    if (DAT_00355004_slideStuckFrames_ < 5)
    {
      // FUN_00257AF0, the pad rumble, fires below the limit. Not ported -- the
      // port has no rumble path.
      ++lead.slopeSlide1ba;
      if (lead.slopeSlide1ba >= kSlideLimit)
      {
        lead.slopeSlide1ba = 1;
      }
    }
    else
    {
      // Wedged for five frames. 0x1D is the one value FUN_00256BB8 does not
      // refuse the pad on, so the player can walk or jump out of it.
      lead.slopeSlide1ba = kSlideStuck;
    }
  }

  void OriginalPlayerController::FUN_00253080_update_drift(std::uint32_t frameTicks, float stickMagnitude)
  {
    auto &lead = entity();
    const std::size_t primitive = static_cast<std::uint16_t>(lead.groundPrimitive0a) & 0x3FFFu;
    if (lead.groundPrimitive0a < 0 || movingFloorMap_ == nullptr ||
        primitive >= movingFloorMap_->DAT_003556b0_dRecords78.size() ||
        primitive >= movingFloorMap_->DAT_003556ac_dRecords80.size())
    {
      FUN_00251cd0_reset_slide();
      return;
    }

    const bool grounded = (lead.collisionFlags0c & 1u) != 0;
    float stick = stickMagnitude;
    // The class comes off the map record rather than the entity's +0x6C, which
    // ORs level corners together and keeps its value after opcode 0xA7 retags
    // the map.
    if ((movingFloorMap_->DAT_003556b0_dRecords78[primitive].terrainFlags & kTerrainClassMask) == kTerrainClassIce)
    {
      // The states that own the body keep the slide but lose the stick: every
      // attack and spell (0x1C up), the chest cutscene (0x0C..0x14), the
      // knockback and the script-driven state.
      const std::uint16_t state = lead.state60;
      if (static_cast<std::int16_t>(state) >= 0x1C || (state >= 0x0C && state <= 0x14) ||
          state == kStateHitKnockback || state == kStateScriptDriven)
      {
        stick = 0.0f;
      }
    }
    else if (!grounded && (DAT_0031e190_driftX_ != 0.0f || DAT_0031e194_driftZ_ != 0.0f))
    {
      // Off the ice in the air: the momentum carries until the landing.
      stick = 0.0f;
    }
    else
    {
      FUN_00251cd0_reset_slide();
      return;
    }

    const float push = static_cast<float>(frameTicks) * stick *
                       ((kDAT_0031e188_push / 2000.0f) * 0.0078125f * 0.03125f);
    float pushX = push * std::cos(lead.facingRadians5c);
    float pushZ = push * std::sin(lead.facingRadians5c);
    if (grounded)
    {
      const auto &normal = movingFloorMap_->DAT_003556ac_dRecords80[primitive].normal;
      const float pull = (1.0f - normal.z) * kDAT_0031e18c_downhill;
      if (kDAT_00352870_minimumPull <= pull)
      {
        pushX += pull * normal.x;
        pushZ += pull * normal.y;
      }
    }

    if ((lead.collisionFlags0c & kPhysicsBlocked0c) != 0)
    {
      FUN_00251cd0_reset_slide();
    }

    // What this frame takes off: 1.5% of the speed plus a flat 0.001, and never
    // more than all of it.
    const float driftX = DAT_0031e190_driftX_;
    const float driftZ = DAT_0031e194_driftZ_;
    float speed = std::sqrt(driftX * driftX + driftZ * driftZ);
    float lossX = 0.0f;
    float lossZ = 0.0f;
    if (kDAT_00352874_minimumSpeed <= speed)
    {
      lossX = driftX * kDAT_0031e19c_friction / speed;
      lossZ = driftZ * kDAT_0031e19c_friction / speed;
    }
    else
    {
      speed = 0.0f;
    }
    lossX += driftX * kDAT_0031e198_drag;
    lossZ += driftZ * kDAT_0031e198_drag;
    if (speed < std::sqrt(lossX * lossX + lossZ * lossZ))
    {
      lossX = driftX;
      lossZ = driftZ;
    }

    DAT_0031e190_driftX_ = driftX + pushX - lossX;
    DAT_0031e194_driftZ_ = driftZ + pushZ - lossZ;
    lead.desiredDeltaX30 = DAT_0031e190_driftX_;
    lead.desiredDeltaZ34 = DAT_0031e194_driftZ_;
  }

} // namespace orphen::ported::player
