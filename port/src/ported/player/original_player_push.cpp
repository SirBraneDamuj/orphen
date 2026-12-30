// Pushing heavy props: PTR_FUN_0031E0E8[8], 0x002542F8. Ghidra never made a
// function of it, so there is no src/ file; this is read from the disassembly.
//
// FUN_00252828 enters it when Cross is pressed at a streamed prop that has a
// weight (+0x132) and +0x02 bit 0x10. The stick, rounded to the nearest quarter
// turn of the world, pushes the prop and the player by the same step. The
// animation is the state's whole output for a script: s09_e016's wall slides
// while the lead is in animation 0x2D and facing it.

#include "ported/player/original_player_controller.h"

#include "ported/entity/actor_frame_update.h"
#include "ported/entity/original_dust_pool.h"
#include "ported/model/psc3_skeleton.h"

#include <cmath>

namespace orphen::ported::player
{
  namespace
  {
    using orphen::ported::model::FUN_002166e8_angle_delta;

    // 0x003528FC..0x00352930.
    constexpr float kDAT_003528fc_twoPi = 6.283184051513672f;
    constexpr float kDAT_00352908_cone = 0.5235986709594727f; // 30 degrees
    constexpr float kDAT_00352910_level = 0.20000000298023224f;
    constexpr float kDAT_00352914_reach = 0.4000000059604645f;
    constexpr float kDAT_00352918_stepUnit = 1.220703143189894e-05f;
    constexpr float kDAT_0035291c_dustDrop = 0.15000000596046448f;
    constexpr float kDAT_00352928_holdReach = 0.10000000149011612f;

    constexpr std::uint16_t kAnimationHold = 0x2C;
    constexpr std::uint16_t kAnimationPush = 0x2D;
    constexpr std::size_t kScrapeMusicSlot = 7;
    constexpr std::int32_t kScrapeTicks = 0x3C0;
  } // namespace

  // FUN_00251ED8:74-79: the scrape fades out 30 frames after the last shove.
  void OriginalPlayerController::FUN_00251ed8_step_push_scrape(std::uint32_t frameTicks)
  {
    if (DAT_00355cce_pushScrape_ <= 0)
    {
      return;
    }
    DAT_00355cce_pushScrape_ -= static_cast<std::int32_t>(frameTicks);
    if (DAT_00355cce_pushScrape_ < 1)
    {
      DAT_00355cce_pushScrape_ = 0;
      if (actionEffect_.actorEnvironment)
      {
        const auto environment = actionEffect_.actorEnvironment(frameTicks);
        if (environment.FUN_00206260_ramp_down_music_slot)
        {
          environment.FUN_00206260_ramp_down_music_slot(kScrapeMusicSlot, 0x19, 0);
        }
      }
    }
  }

  void OriginalPlayerController::LAB_002542f8_update_push(std::uint32_t frameTicks,
                                                          const OriginalPlayerFrameInput &input)
  {
    auto *prop = poolSlot(entity().interactTarget198);
    if (prop == nullptr)
    {
      FUN_00252d88_return_to_idle_state();
      return;
    }

    const float dx = prop->positionX20 - entity().positionX20;
    const float dz = prop->positionZ24 - entity().positionZ24;
    const float toProp = std::atan2(dz, dx);
    const float distance = std::sqrt(dx * dx + dz * dz);
    const float rise = entity().positionY28 - prop->positionY28;
    const bool level = -kDAT_00352910_level < rise && rise < kDAT_00352910_level;
    const auto withinCone = [toProp](float heading)
    {
      const float offset = FUN_002166e8_angle_delta(heading, toProp);
      return -kDAT_00352908_cone < offset && offset < kDAT_00352908_cone;
    };

    if (input.stickMagnitude == 0.0f)
    {
      // Hands on it, waiting. Cross again lets go.
      if (!input.interactPressed && withinCone(entity().facingRadians5c) && level &&
          distance < entity().radius54 + prop->radius54 + kDAT_00352928_holdReach)
      {
        entity().animationA0 = kAnimationHold;
        return;
      }
      FUN_00252d88_return_to_idle_state();
      return;
    }

    // The caller has already turned the stick by the camera, as it does for
    // FUN_00256AB0. Truncated degrees, then rounded to a multiple of 90.
    const float stick = std::atan2(input.cameraRelativeMove.y, input.cameraRelativeMove.x);
    int degrees = static_cast<int>(stick * 360.0f / kDAT_003528fc_twoPi);
    degrees += degrees >= 0 ? 45 : -45;
    degrees -= degrees % 90;
    const float heading = static_cast<float>(degrees) * kDAT_003528fc_twoPi / 360.0f;

    if (!withinCone(heading) || !level || !(distance < prop->radius54 + kDAT_00352914_reach))
    {
      FUN_00252d88_return_to_idle_state();
      return;
    }

    const auto environment = actionEffect_.actorEnvironment
                                 ? actionEffect_.actorEnvironment(frameTicks)
                                 : orphen::ported::entity::ActorEnvironment{};
    // Too heavy still strains at it, it just does not move.
    const int push = (static_cast<int>(environment.DAT_00343691_strength) -
                      static_cast<int>(prop->objectByte132)) * 4 + 0x10;
    if (push >= 0)
    {
      const float step = static_cast<float>(frameTicks) * static_cast<float>(push) * kDAT_00352918_stepUnit;
      entity().facingRadians5c = heading;
      prop->desiredDeltaX30 = step * std::cos(heading);
      prop->desiredDeltaZ34 = step * std::sin(heading);
      entity().desiredDeltaX30 += prop->desiredDeltaX30;
      entity().desiredDeltaZ34 += prop->desiredDeltaZ34;
      prop->fadeRamp62 = static_cast<std::uint16_t>(prop->fadeRamp62 + 1);
      if ((prop->fadeRamp62 & 7u) == 0)
      {
        if (environment.DAT_00355a9c_dust != nullptr)
        {
          environment.DAT_00355a9c_dust->FUN_002198a0_spawn_script_ring(
              prop->positionX20, prop->positionZ24, prop->positionY28 - kDAT_0035291c_dustDrop,
              kDAT_00352914_reach, prop->radius54, 0.0f, prop->radius54, 10,
              prop->objectByte132 * 2, 4, environment.random);
        }
        // FUN_00267A80(-8, ...) comes first here: a stereo balance for music
        // slot 8 from where the prop is. The sequencer has no balance yet.
        if (environment.FUN_00205d90_play_music_slot)
        {
          environment.FUN_00205d90_play_music_slot(kScrapeMusicSlot, 1000);
        }
        DAT_00355cce_pushScrape_ = kScrapeTicks;
      }
    }
    entity().animationA0 = kAnimationPush;
  }

} // namespace orphen::ported::player
