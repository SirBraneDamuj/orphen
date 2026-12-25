#include "ported/entity/original_corridor_camera.h"

#include "ported/camera/original_camera_path.h"
#include "ported/camera/original_field_camera.h"
#include "ported/entity/battle_enemy_helpers.h"
#include "ported/entity/entity_pool.h"
#include "ported/render/original_frame_feedback.h"

#include <array>
#include <cmath>
#include <span>

namespace orphen::ported::entity
{
  namespace
  {
    using orphen::ported::psm2::Vec3;

    inline constexpr float kDAT_003539fc_shot4Swing = -1.2217302322387695f; // -70 degrees
    inline constexpr float kTau = 6.283184051513672f;                       // 0x353a00 / a10
    inline constexpr float kQuarterTurn = 1.570796012878418f;               // 0x353a0c / a1c / a24 / a4c
    inline constexpr float kPi = 3.141592025756836f;                        // 0x353a38 / a44
    inline constexpr float kDAT_00353a28_sway = -1.570796012878418f;
    inline constexpr float kDAT_00353a2c_sway1 = -1.7453289031982422f;
    inline constexpr float kDAT_00353a30_sway2 = -1.3962631225585938f;
    inline constexpr float kDAT_00353a34_swayRate = 0.0008726645028218627f;
    inline constexpr float kTenDegrees = 0.17453289031982422f;              // 0x353a3c / a48

    // DAT_00353a58 / a5c: where shot 12 stands.
    inline constexpr Vec3 kDAT_00353a58_shot12Eye{0.558f, 26.683f, 0.0f};

    struct Director
    {
      std::int32_t iGpffffb3f0_installed = 0;
      std::int32_t iGpffffb3f4_shot = 0;
      std::int32_t iGpffffb3f8_priority = 0;
      std::int32_t iGpffffb3fc_subShot = 0;
      std::int32_t iGpffffb400_builtFor = 0;
      std::int32_t iGpffffb404_elapsed = 0;
      std::uint8_t uGpffffb408_side = 1;
      float fGpffffb40c_sway = 0.0f;
      float fGpffffb410_swayBase = 0.0f;
      float DAT_0058b1a4_shot0EyeY = 0.0f;
    };
    Director &director()
    {
      static Director value{};
      return value;
    }

    // One of the four camera paths, 0x0034EC70..0x0034ED7C.
    struct PathShot
    {
      std::span<const Vec3> eyes;
      std::span<const float> rolls;
      std::span<const float> zooms;
      std::span<const Vec3> looks;
      int limit;    // iGpffffb404's cap, in ticks
      int duration; // FUN_00218158's, in ticks / 32
      // Shots 7 and 8 stop the clock at the cap and hold the last point; 10
      // and 11 stop stepping, which holds it too.
      bool clamps;
      bool rideBoss;
    };

    const PathShot &pathShot(std::int16_t shot)
    {
      static constexpr std::array<float, 3> noRoll{};
      static constexpr std::array<Vec3, 2> eyes7{{{0.627f, -2.492f, 0.063f}, {-0.637f, -2.553f, 0.063f}}};
      static constexpr std::array<float, 2> zoom7{{2.0f, 2.0f}};
      static constexpr std::array<Vec3, 1> look7{{{0.091f, -0.163f, 1.0f}}};
      static constexpr std::array<Vec3, 2> eyes8{{{-0.637f, -2.553f, 0.063f}, {0.5f, -3.074f, 0.0f}}};
      static constexpr std::array<float, 2> zoom8{{2.0f, 1.5f}};
      static constexpr std::array<Vec3, 2> look8{{{0.091f, -0.163f, 1.0f}, {0.091f, -0.469f, 0.7f}}};
      static constexpr std::array<Vec3, 3> eyes10{
          {{1.498f, 27.181f, 1.396f}, {0.028f, 26.836f, 0.616f}, {-1.602f, 27.34f, 0.611f}}};
      static constexpr std::array<float, 3> zoom10{{1.0f, 2.0f, 1.0f}};
      static constexpr std::array<Vec3, 2> look10{{{0.032f, 29.28f, 1.203f}, {-0.412f, 30.426f, 0.699f}}};
      static constexpr std::array<Vec3, 2> eyes11{{{0.558f, 26.683f, 0.0f}, {1.872f, 27.478f, 0.0f}}};
      static constexpr std::array<float, 2> zoom11{{1.5f, 1.0f}};
      static constexpr std::array<Vec3, 1> look11{{{0.03f, 29.105f, 1.154f}}};

      static const PathShot shot7{eyes7, std::span<const float>(noRoll).first(2), zoom7, look7,
                                  0xF00, 0x78, true, true};
      static const PathShot shot8{eyes8, std::span<const float>(noRoll).first(2), zoom8, look8,
                                  0x2580, 300, true, true};
      static const PathShot shot10{eyes10, noRoll, zoom10, look10, 0x780, 0x3C, false, false};
      static const PathShot shot11{eyes11, std::span<const float>(noRoll).first(2), zoom11, look11,
                                   0x1680, 0xB4, false, false};
      switch (shot)
      {
      case 7:
        return shot7;
      case 8:
        return shot8;
      case 10:
        return shot10;
      default:
        return shot11;
      }
    }
  } // namespace

  std::uint8_t DAT_00355378_corridorCameraSide()
  {
    return director().uGpffffb408_side;
  }

  void FUN_0029eca8_corridor_camera(std::int16_t shot,
                                    std::int16_t subShot,
                                    std::int16_t priority,
                                    const OriginalEntity &boss,
                                    std::size_t slot,
                                    const ActorEnvironment &environment)
  {
    if (environment.camera == nullptr || environment.entityPool == nullptr)
    {
      return;
    }
    auto &camera = *environment.camera;
    auto *smear = environment.DAT_00343878_frameFeedback;
    Director &self = director();
    const auto zoom = [&camera](float scale)
    { camera.setZoomLog2(orphen::ported::camera::FUN_00218230_zoomLog2(scale)); };

    if (shot < 0)
    {
      self.iGpffffb3f8_priority = -1;
      self.iGpffffb3f0_installed = 0;
      self.iGpffffb400_builtFor = -1;
      self.iGpffffb3f4_shot = -1;
      zoom(1.0f);
      return;
    }
    if (self.iGpffffb3f0_installed == 0)
    {
      camera.FUN_00217e18_release_manual_camera(true);
      camera.FUN_00217d70_set_manual_camera(Vec3{}, Vec3{});
      self.iGpffffb3f0_installed = 1;
      self.iGpffffb3fc_subShot = 0;
    }
    else if (priority < self.iGpffffb3f8_priority)
    {
      return;
    }
    if (subShot > 0)
    {
      self.iGpffffb3fc_subShot = subShot;
    }
    self.iGpffffb3f4_shot = shot;
    self.iGpffffb3f8_priority = priority;

    const OriginalEntity &player = environment.entityPool->slot(0);
    const std::int32_t sub = self.iGpffffb3fc_subShot;
    const auto ticks = static_cast<std::int32_t>(environment.frameTicks);
    // Uninitialised stack in the original for a sub-shot with no arm. Every
    // call the boss makes has one.
    Vec3 eye = camera.DAT_0058c0a8_eye();
    Vec3 look = camera.DAT_0058be90_lookAt();

    switch (shot)
    {
    case 0:
      if (sub != self.iGpffffb400_builtFor)
      {
        if (sub == 2)
        {
          self.DAT_0058b1a4_shot0EyeY = 20.0f;
        }
        self.iGpffffb400_builtFor = sub;
      }
      if (sub == 1)
      {
        eye = Vec3{boss.positionX20 - 1.564f, boss.positionZ24 - 1.332f, 0.506f};
        look = Vec3{boss.positionX20 + 0.443f, boss.positionZ24 + 0.424f, 1.186f};
      }
      else if (sub == 2)
      {
        eye = Vec3{boss.positionX20, self.DAT_0058b1a4_shot0EyeY, boss.positionY28};
        look = Vec3{boss.positionX20, boss.positionZ24, boss.positionY28 + 2.0f};
      }
      break;

    case 4:
    {
      // The roll grows with the gap over the first two units.
      const float distance = battle_enemy::FUN_0023a4e8_distance(player, boss);
      const float lean = 2.0f < distance ? 1.0f : distance * 0.5f;
      if (sub == 1)
      {
        if (smear != nullptr)
        {
          smear->FUN_00264448_set_alpha(100);
        }
        look = Vec3{boss.positionX20, boss.positionZ24, boss.positionY28 + 1.0f};
        eye.x = player.positionX20 + 2.0f * std::cos(kDAT_003539fc_shot4Swing);
        eye.y = player.positionZ24 + 2.0f * std::sin(kDAT_003539fc_shot4Swing);
        eye.z = -0.1f;
        camera.setRoll((lean * 15.0f * kTau) / 360.0f);
        zoom(1.5f);
      }
      else if (sub == 2)
      {
        if (smear != nullptr)
        {
          smear->FUN_00264470_set_alpha_and_transform(
              0x50, 0x20, smear->DAT_0034387a_offsetY(), smear->DAT_0034387c_scaleX(),
              smear->DAT_0034387e_scaleY(), smear->DAT_00343880_rotation());
        }
        look = Vec3{boss.positionX20, boss.positionZ24, boss.positionY28 + 0.3f};
        eye.x = boss.positionX20 + 2.0f * std::cos(kQuarterTurn) + 0.3f;
        eye.y = boss.positionZ24 + 2.0f * std::sin(kQuarterTurn);
        eye.z = boss.positionY28 + 0.1f;
        camera.setRoll((-(lean * 15.0f) * kTau) / 360.0f);
        zoom(1.5f);
      }
      else if (sub == 3)
      {
        if (smear != nullptr)
        {
          smear->FUN_00264448_set_alpha(0x50);
          smear->set_DAT_0034387c_scale(10, 10);
        }
        look = Vec3{player.positionX20 - 0.3f, player.positionZ24, player.positionY28};
        eye.x = (boss.positionX20 + std::cos(kQuarterTurn) * 0.7f) - 0.5f;
        eye.y = boss.positionZ24 + std::sin(kQuarterTurn) * 0.7f;
        eye.z = boss.positionY28 + 1.5f;
        camera.setRoll(0.0f);
      }
      break;
    }

    case 7:
    case 8:
    case 10:
    case 11:
    {
      const PathShot &path = pathShot(shot);
      if (sub != self.iGpffffb400_builtFor)
      {
        camera.FUN_00217e18_release_manual_camera(true);
        camera.FUN_00217fe8_set_camera_path(path.eyes, path.rolls, path.zooms, path.looks);
        self.iGpffffb404_elapsed = 0;
        self.iGpffffb400_builtFor = sub;
      }
      self.iGpffffb404_elapsed += ticks;
      if (path.limit < self.iGpffffb404_elapsed)
      {
        if (!path.clamps)
        {
          return;
        }
        self.iGpffffb404_elapsed = path.limit;
      }
      camera.FUN_00218158_step_camera_path(self.iGpffffb404_elapsed >> 5, path.duration);
      if (path.rideBoss)
      {
        look = camera.DAT_0058be90_lookAt();
        eye = camera.DAT_0058c0a8_eye();
        look.x += boss.positionX20;
        look.y += boss.positionZ24;
        eye.x += boss.positionX20;
        eye.y += boss.positionZ24;
        camera.FUN_00217d10_set_look_at(look);
        camera.FUN_00217d40_set_eye(eye);
      }
      if (shot == 7 && smear != nullptr)
      {
        smear->FUN_00264448_set_alpha(0x6E);
      }
      return;
    }

    case 9:
    {
      if (sub != self.iGpffffb400_builtFor)
      {
        self.fGpffffb410_swayBase = kQuarterTurn;
        self.fGpffffb40c_sway = sub == 1   ? kDAT_00353a2c_sway1
                                : sub == 2 ? kDAT_00353a30_sway2
                                           : kDAT_00353a28_sway;
        self.iGpffffb400_builtFor = sub;
      }
      float swing = 0.0f;
      const float step = static_cast<float>(ticks) * kDAT_00353a34_swayRate * 0.03125f;
      if (sub == 1)
      {
        const float limit = (self.fGpffffb410_swayBase - kPi) + kTenDegrees;
        swing = self.fGpffffb40c_sway + step;
        self.fGpffffb40c_sway = swing;
        self.uGpffffb408_side = swing <= limit ? 1 : 2;
      }
      else if (sub == 2)
      {
        const float limit = (self.fGpffffb410_swayBase - kPi) - kTenDegrees;
        swing = self.fGpffffb40c_sway - step;
        self.fGpffffb40c_sway = swing;
        self.uGpffffb408_side = limit <= swing ? 2 : 1;
      }
      const float distance = battle_enemy::FUN_0023a4e8_distance(player, boss);
      float lift = 4.0f < distance ? 1.0f : distance * 0.25f;
      lift = (lift <= 0.0f ? 0.0f : lift) * 1.2999999523162842f;
      look = Vec3{player.positionX20 + std::cos(kQuarterTurn),
                  player.positionZ24 + std::sin(kQuarterTurn), 0.8f};
      eye = Vec3{player.positionX20 + 2.0f * std::cos(swing),
                 player.positionZ24 + 2.0f * std::sin(swing), player.positionY28 + lift};
      break;
    }

    case 12:
      if (environment.FUN_0020dc88_bone_point)
      {
        look = environment.FUN_0020dc88_bone_point(slot, 0, Vec3{});
      }
      if (1.5f < look.z)
      {
        look.z = 1.5f;
      }
      eye = kDAT_00353a58_shot12Eye;
      break;

    default:
      return;
    }

    camera.FUN_00217d10_set_look_at(look);
    camera.FUN_00217d40_set_eye(eye);
  }
} // namespace orphen::ported::entity
