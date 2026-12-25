#include "ported/entity/original_white_out.h"

#include "ported/render/original_screen_fade.h"

namespace orphen::ported::entity
{
  namespace
  {
    inline constexpr float kUGpffff8688_whiteOutShake = 0.100000001490116f;
    inline constexpr float kUGpffff868c_whiteOutShake = 0.100000001490116f;

    struct WhiteOut
    {
      std::uint32_t colour = 0; // iGpffffbd04
      std::uint8_t level = 0;   // iGpffffbd08
      std::uint16_t now = 0;    // uGpffffaed8
      std::uint16_t span = 0;   // uGpffffaeda
      std::int16_t phase = 0;   // sGpffffaedc
    };
    WhiteOut &DAT_00355c74_whiteOut()
    {
      static WhiteOut value{};
      return value;
    }

    // FUN_0025D0E0 is per-frame: it pushes one screen-sized sprite into *this*
    // frame's draw list, so a caller that stops calling it stops covering the
    // screen. PortRuntime::update now clears the overlay at the top of every
    // frame to match, which makes this release redundant; it is kept so the
    // boss does not depend on where in the frame it runs.
    void release_overlay(const ActorEnvironment &environment)
    {
      if (environment.DAT_0025d0e0_screenFade != nullptr)
      {
        environment.DAT_0025d0e0_screenFade->FUN_0025d0e0_set_overlay(0, 0);
      }
    }
  } // namespace

  void FUN_0023abb0_arm_white_out(std::uint32_t colour)
  {
    WhiteOut &flash = DAT_00355c74_whiteOut();
    flash.colour = colour;
    flash.span = 0x1900;
    flash.now = 0;
    flash.phase = 0;
    flash.level = 0;
  }

  // Returns true once, on the frame the last phase runs out.
  bool FUN_0023abd0_step_white_out(const ActorEnvironment &environment)
  {
    WhiteOut &flash = DAT_00355c74_whiteOut();
    const std::int32_t ticksInt = static_cast<std::int32_t>(environment.frameTicks & 0xFFFFu);
    const std::uint16_t was = flash.now;
    const float span = static_cast<float>(static_cast<std::int16_t>(flash.span));
    const auto level = [&flash, span](float scale)
    {
      const float through = static_cast<float>(static_cast<std::int16_t>(flash.now)) / span;
      flash.level = static_cast<std::uint8_t>(through * scale);
    };

    bool done = false;
    bool shake = false;
    if (flash.phase == 0 || flash.phase == 2 || flash.phase == 4)
    {
      // The rising arms. Phase 0 climbs to full, the other two to half.
      level(flash.phase == 0 ? 255.0f : 128.0f);
      flash.now = static_cast<std::uint16_t>(was + ticksInt);
      if (static_cast<std::int16_t>(flash.span) < static_cast<std::int16_t>(flash.now))
      {
        flash.now = flash.phase == 0 ? 0x03C0 : 0x01E0;
        flash.phase = static_cast<std::int16_t>(flash.phase + 1);
        flash.span = flash.now;
      }
      shake = true;
    }
    else if (flash.phase == 1 || flash.phase == 3)
    {
      level(flash.phase == 1 ? 255.0f : 128.0f);
      flash.now = static_cast<std::uint16_t>(was - ticksInt);
      if (static_cast<std::int16_t>(flash.now) < 0)
      {
        flash.phase = static_cast<std::int16_t>(flash.phase + 1);
        flash.span = 0x01E0;
        flash.now = 0;
      }
      shake = true;
    }
    else if (flash.phase == 5)
    {
      const float through = static_cast<float>(static_cast<std::int16_t>(flash.now)) /
                            static_cast<float>(static_cast<std::int16_t>(flash.span));
      flash.level = static_cast<std::uint8_t>(through * 128.0f);
      flash.now = static_cast<std::uint16_t>(was - ticksInt);
      if (static_cast<std::int16_t>(flash.now) < 0)
      {
        flash.phase = 6;
        release_overlay(environment);
        return true;
      }
      if (environment.FUN_0022dcf0_shake_camera)
      {
        environment.FUN_0022dcf0_shake_camera(kUGpffff868c_whiteOutShake, 100);
      }
      // FUN_0023BBD8((through * 10) / 1000, 1): the rumble. No rumble path.
    }

    if (shake && environment.FUN_0022dcf0_shake_camera)
    {
      environment.FUN_0022dcf0_shake_camera(kUGpffff8688_whiteOutShake, 100);
    }
    if (environment.DAT_0025d0e0_screenFade != nullptr)
    {
      environment.DAT_0025d0e0_screenFade->FUN_0025d0e0_set_overlay(flash.colour, flash.level);
    }
    return done;
  }
} // namespace orphen::ported::entity
